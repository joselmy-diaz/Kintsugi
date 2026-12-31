"""kintsugi-installer gateway-setup, renew, status y off (la parte con root de una pasarela), sin
tocar el sistema: con KINTSUGI_DATA busca /usr/bin, /run, /etc y /proc en DATA/root, y ahí los
programas (dinitctl, systemctl, useradd) son guiones que apuntan lo que se les pide.

uso: gateway_setup.py kintsugictl kintsugid kintsugi-installer
"""
import hashlib, ipaddress, json, os, shutil, socket, ssl, stat, subprocess, threading, time
from harness import main

# $R es DATA/root. Un servicio en marcha es un proceso en $R/proc. Con $R/fail, falla esa orden.
FAKE = r"""#!/bin/sh
R=$(cd "$(dirname "$0")/../.." && pwd)
echo "$(basename "$0") $*" >> "$R/calls"
env | grep -vE '^(PATH|LC_ALL|PWD|SHLVL|_|OLDPWD)=' >> "$R/env"
if [ -f "$R/fail" ] && [ "$(cat "$R/fail")" = "$(basename "$0") $*" ]; then echo "fake failure" >&2; exit 3; fi
gateway() { mkdir -p "$R/proc/77"; [ -f "$R/dies" ] || echo kintsugi-gatewa > "$R/proc/77/comm"; }
"""
PROGRAMS = {
    "useradd": """for name; do :; done; echo "$name:x:$(id -u):$(id -g)::/:/usr/bin/nologin" >> "$R/etc/passwd"\n""",
    "dinitctl": """case "$1 $2" in
"enable kintsugi-gateway") mkdir -p "$R/etc/dinit.d/boot.d"; ln -s ../x "$R/etc/dinit.d/boot.d/kintsugi-gateway"; gateway ;;
"disable kintsugi-gateway") rm "$R/etc/dinit.d/boot.d/kintsugi-gateway" ;;
"start kintsugi-gateway") gateway ;;
"stop kintsugi-gateway") rm -rf "$R/proc/77" ;;
"reload kintsugi-gateway") echo "service not loaded" >&2; exit 1 ;;
"stop kintsugi") [ ! -e "$R/proc/77/comm" ] || { echo "it has dependents" >&2; exit 1; } ;;
esac\n""",
    "systemctl": """W="$R/etc/systemd/system/multi-user.target.wants"; case "$1 $2" in
"enable kintsugi-gateway") mkdir -p "$W"; ln -s ../x "$W/kintsugi-gateway.service" ;;
"disable kintsugi-gateway") rm "$W/kintsugi-gateway.service" ;;
"start kintsugi-gateway") gateway ;;
"stop kintsugi-gateway") rm -rf "$R/proc/77" ;;
esac\n""",
}


class System:
    """Un sistema de mentira con dinit o systemd, en la carpeta del demonio de prueba."""

    def __init__(self, daemon, init):
        self.daemon, self.init, self.root = daemon, init, os.path.join(daemon.data, "root")
        shutil.rmtree(self.root, ignore_errors=True)
        for name in ("gateway", "gateway.conf"):
            path = os.path.join(daemon.data, name)
            shutil.rmtree(path) if os.path.isdir(path) else os.path.exists(path) and os.remove(path)
        folders = ["usr/bin", "etc", "proc/1"]
        folders += ["run", "usr/local/lib/dinit.d"] if init == "dinit" else ["run/systemd/system", "usr/lib/systemd/system"]
        for f in folders:
            os.makedirs(self.path(f))
        if init == "dinit":
            self.write("run/dinitctl", "")
        self.write("etc/passwd", "root:x:0:0::/root:/bin/sh\n")
        self.write("proc/1/comm", "init\n")
        self.write("usr/bin/nologin", "")
        for name in ("useradd", "dinitctl" if init == "dinit" else "systemctl"):
            self.write("usr/bin/" + name, FAKE + PROGRAMS[name])
            os.chmod(self.path("usr/bin/" + name), 0o755)

    def path(self, name):
        return os.path.join(self.root, name)

    def write(self, name, text):
        with open(self.path(name), "w") as f:
            f.write(text)

    def service(self):
        self.write("usr/local/lib/dinit.d/kintsugi-gateway" if self.init == "dinit"
                   else "usr/lib/systemd/system/kintsugi-gateway.service", "")

    def calls(self):
        """Lo que se ha pedido desde la última vez."""
        try:
            with open(self.path("calls")) as f:
                return f.read().splitlines()
        except FileNotFoundError:
            return []
        finally:
            self.write("calls", "")

    def run(self, order, *args):
        """kintsugi-installer gateway-ORDER ARGS...: (código, stdout + stderr)."""
        r = subprocess.run([self.daemon.env["KINTSUGI_INSTALLER"], "--data", self.daemon.data, "gateway-" + order, *args], env=self.daemon.env, cwd=self.daemon.work,
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
        return r.returncode, r.stdout

    def status(self):
        return json.loads(self.run("status")[1])


def pem(daemon, name):
    path = os.path.join(daemon.data, "gateway", name)
    with open(path, "rb") as f:
        return f.read(), stat.S_IMODE(os.stat(path).st_mode)


def certificate(daemon, checks, status):
    """El certificado sirve a quien solo confía en él, por el nombre y por cada dirección."""
    folder = os.path.join(daemon.data, "gateway")
    cert, key = os.path.join(folder, "cert.pem"), os.path.join(folder, "key.pem")
    text, mode = pem(daemon, "cert.pem")
    checks("the certificate can be read by everyone and the key only by its user",
           mode == 0o644 and pem(daemon, "key.pem")[1] == 0o600)
    c = status["certificate"]
    der = ssl.PEM_cert_to_DER_cert(text.decode())
    checks("status gives its fingerprint", c["fingerprint"] == hashlib.sha256(der).hexdigest(), str(c))
    left = c["expires"] - time.time()
    checks("it is valid for a year", 364 * 86400 < left <= 365 * 86400, str(left))
    addresses = [n for n in c["names"][1:]]
    parsed = [ipaddress.ip_address(a) for a in addresses]
    checks("its names are the computer and its addresses that others can reach",
           c["names"] and not any(a.is_loopback or a.is_link_local for a in parsed), str(c["names"]))

    server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    server.load_cert_chain(cert, key)
    client = ssl.create_default_context(cafile=cert)   # estricto: nombre, fechas y extensiones
    bad = []
    for name in c["names"]:
        a, b = socket.socketpair()

        def serve():
            try:
                server.wrap_socket(a, server_side=True).close()
            except (OSError, ssl.SSLError):
                a.close()
        t = threading.Thread(target=serve)
        t.start()
        try:
            client.wrap_socket(b, server_hostname=name).close()
        except (OSError, ssl.SSLError) as e:
            bad.append(f"{name}: {e}")
        b.close()
        t.join()
    checks("a client that only trusts it connects by each name", not bad, str(bad))


def setup(daemon, checks, init):
    s = System(daemon, init)
    ctl = "dinitctl" if init == "dinit" else "systemctl"
    first = ["systemctl daemon-reload"] if init == "systemd" else []
    reload = ["dinitctl reload kintsugi-gateway"] if init == "dinit" else []
    begin = [f"{ctl} start kintsugi-gateway"]
    conf = os.path.join(daemon.data, "gateway.conf")

    code, out = s.run("setup")
    checks(f"{init}: without the service it says so and does nothing",
           code == 1 and "is not installed" in out and not s.calls() and not os.path.exists(conf), out)
    s.service()

    daemon.start()   # sin conexiones remotas: hay que reiniciarlo
    code, out = s.run("setup", "--restart-daemon")
    calls = s.calls()
    wanted = ["useradd -r -M -d / -s /usr/bin/nologin kintsugi-gateway"] + first + \
        [f"{ctl} stop kintsugi", f"{ctl} start kintsugi"] + reload + [f"{ctl} enable kintsugi-gateway"] + begin
    checks(f"{init}: setup does each step, in order", code == 0 and calls == wanted, f"{out}\n{calls}")
    with open(conf) as f:
        text = f.read()
    checks(f"{init}: gateway.conf", text.splitlines()[-1] == "gateway_user = kintsugi-gateway"
           and stat.S_IMODE(os.stat(conf).st_mode) == 0o644, text)
    with open(s.path("env")) as f:
        env = f.read()
    checks(f"{init}: the programs do not get the environment of who asks", env == "", env)
    status = s.status()
    certificate(daemon, checks, status)
    del status["certificate"]
    checks(f"{init}: status", status == {"init": init, "installed": True, "enabled": True, "running": True, "user": True,
                                         "gateway_user": "kintsugi-gateway", "problem": None}, str(status))
    daemon.stop()

    daemon.start("yes", "--gateway-user", str(os.getuid() + 1))   # ya acepta a la pasarela
    before = pem(daemon, "cert.pem"), pem(daemon, "key.pem")
    code, out = s.run("setup")
    calls = s.calls()
    checks(f"{init}: again, it keeps the certificate and restarts nothing",
           code == 0 and calls == first + reload + begin and before == (pem(daemon, "cert.pem"), pem(daemon, "key.pem")), f"{out}\n{calls}")
    hup = ["dinitctl signal HUP kintsugi-gateway" if init == "dinit" else "systemctl kill --kill-whom=main --signal=HUP kintsugi-gateway"]
    code, out = s.run("renew", "same-key")
    calls = s.calls()
    checks(f"{init}: renew makes another with the same key, and the gateway reads it without stopping",
           code == 0 and calls == hup and before[0] != pem(daemon, "cert.pem")
           and before[1] == pem(daemon, "key.pem"), f"{out}\n{calls}")
    certificate(daemon, checks, s.status())
    code, out = s.run("renew", "new-key")
    calls = s.calls()
    checks(f"{init}: new-key makes another key",
           code == 0 and calls == hup and before[1] != pem(daemon, "key.pem")
           and pem(daemon, "key.pem")[1] == 0o600, f"{out}\n{calls}")
    certificate(daemon, checks, s.status())
    daemon.stop()

    daemon.start()
    s.calls()
    s.write("fail", f"{ctl} stop kintsugi")
    code, out = s.run("setup", "--restart-daemon")
    calls = s.calls()
    checks(f"{init}: if the daemon does not stop, both are started again",
           code == 1 and calls == first + [f"{ctl} stop kintsugi-gateway", f"{ctl} stop kintsugi", f"{ctl} start kintsugi"]
           + reload + begin and "could not stop the daemon" in out and s.status()["running"], f"{out}\n{calls}")
    os.remove(s.path("fail"))
    code, out = s.run("setup", "--restart-daemon")
    calls = s.calls()
    checks(f"{init}: the gateway stops before the daemon", code == 0 and calls == first + [
        f"{ctl} stop kintsugi-gateway", f"{ctl} stop kintsugi", f"{ctl} start kintsugi"] + reload + begin, f"{out}\n{calls}")
    daemon.stop()

    s.write("dies", "")
    shutil.rmtree(s.path("proc/77"))
    code, out = s.run("setup")
    checks(f"{init}: a gateway that ends at once is an error", code == 1 and "ended as soon as it started" in out, out)
    os.remove(s.path("dies"))
    s.run("setup")
    s.calls()

    os.remove(os.path.join(daemon.data, "gateway", "key.pem"))
    code, out = s.run("setup")
    checks(f"{init}: a certificate without its key is not replaced", code == 1 and "renew --new-key" in out and not s.calls(), out)
    code, out = s.run("renew", "same-key")
    checks(f"{init}: nor renewed without it", code == 1 and "renew --new-key" in out and not s.calls(), out)
    os.symlink("/etc/hostname", os.path.join(daemon.data, "gateway", "key.pem"))
    code, out = s.run("setup")
    checks(f"{init}: nor a key that is a link", code == 1 and "key.pem: " in out and not s.calls(), out)

    code, out = s.run("off")
    calls = s.calls()
    status = s.status()
    checks(f"{init}: off stops it and forgets the user, and the certificate stays",
           code == 0 and calls == [f"{ctl} disable kintsugi-gateway", f"{ctl} stop kintsugi-gateway"]
           and not os.path.exists(conf) and status["certificate"] and not status["enabled"] and not status["running"],
           f"{out}\n{calls}\n{status}")
    code, out = s.run("off")
    checks(f"{init}: off twice is not an error", code == 0, out)


def expiry(daemon, checks):
    """Lo que dice de un certificado que caduca, y el que hizo otro."""
    if not shutil.which("openssl"):
        return
    s = System(daemon, "dinit")
    s.service()
    code, out = s.run("renew", "same-key")
    checks("nothing to renew yet", code == 1 and "setup makes it" in out, out)
    s.run("setup")
    s.calls()
    folder = os.path.join(daemon.data, "gateway")
    cert, key = os.path.join(folder, "cert.pem"), os.path.join(folder, "key.pem")

    def make(days, *signer):
        ends = time.strftime("%Y%m%d%H%M%SZ", time.gmtime(time.time() + days * 86400))
        subprocess.run(["openssl", "req", "-x509", "-new", "-key", key, "-subj", "/CN=here", "-not_before", "20200101000000Z",
                        "-not_after", ends, *signer, "-out", cert], check=True, capture_output=True)
    other = os.path.join(daemon.work, "authority.pem")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes", "-subj", "/CN=authority",
                    "-keyout", other + ".key", "-out", other], check=True, capture_output=True)
    make(20, "-CA", other, "-CAkey", other + ".key")
    before = pem(daemon, "cert.pem")
    code, out = s.run("renew", "same-key")
    checks("one of an authority is not replaced", code == 1 and "was not made by kintsugictl" in out and before == pem(daemon, "cert.pem")
           and not s.calls(), out)


def orders(daemon, checks):
    s = System(daemon, "dinit")
    os.remove(s.path("run/dinitctl"))
    code, out = s.run("setup")
    checks("without dinit or systemd it says so", code == 1 and "neither dinit nor systemd" in out, out)
    state = s.status()
    checks("status without anything", not state["running"] and state["certificate"] is None, str(state))
    for args in (["bogus"], ["setup", "--renew"], ["renew", "new"], ["renew"], ["status", "x"], ["off", "x"]):
        code, out = s.run(*args)
        checks(f"gateway-{' '.join(args)}: an error", code != 0 and not s.calls(), out)
    with open(os.path.join(daemon.data, "gateway.conf"), "w") as f:
        f.write("gateway_user = kintsugi-gateway\n")
    os.chmod(os.path.join(daemon.data, "gateway.conf"), 0o666)
    checks("status says what is wrong with gateway.conf", "nobody else can write" in (s.status()["problem"] or ""))
    checks("nothing was run", not s.calls())


def run(daemon, checks, options):
    for init in "dinit", "systemd":
        setup(daemon, checks, init)
    expiry(daemon, checks)
    orders(daemon, checks)


if __name__ == "__main__":
    main("gateway_setup", run)
