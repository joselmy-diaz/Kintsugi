"""kintsugictl remote connect: conectarse al demonio de otra máquina con un código.

La pasarela y el demonio de allí son de mentira y calculan los HMAC por su cuenta: si
el cliente cambia de cuentas, no coinciden. Lo que se guarda va a una carpeta temporal.

uso: connect.py kintsugictl kintsugid kintsugi-installer
"""
import hashlib, hmac, json, os, pty, re, select, shutil, ssl, stat, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from gateway import Gateway
from harness import PATIENCE, SCRIPTS, main

CODE = "K7QF2M9X4TRC8WPD"
SHOWN = "K7QF-2M9X-4TRC-8WPD"
TOKEN = "QSB0b2tlbg/+" * 20 + "QQ=="
EXPIRES = 4000000000
WELCOME = json.dumps({"version": 1, "ok": True, "remote": "laptop", "expires": EXPIRES,
                      "permissions": [{"permission": "modules.use", "scope": "fileshare"}]}, separators=(",", ":"))
REFUSED = '{"version":1,"ok":false,"code":"pair","error":"the code is wrong, was already used or expired"}'
CLIENT = os.path.join(SCRIPTS, "client.pz")


def mac(key, text):
    return hmac.new(key.encode(), text.encode(), hashlib.sha256).hexdigest()


def certificate(work, name, names, signer=None, key=None, days=2):
    """(archivo con clave y certificado, el certificado solo, su huella); con `key`, para la clave de ese archivo"""
    path = os.path.join(work, name)
    extra = ["-CA", signer, "-CAkey", signer] if signer else []
    subprocess.run(["openssl", "req", "-x509", *(["-new", "-key", key] if key else ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes"]),
                    "-subj", "/CN=" + name, "-addext", "subjectAltName=" + names, *extra,
                    "-not_before", "20200101000000Z", "-not_after", time.strftime("%Y%m%d%H%M%SZ", time.gmtime(time.time() + days * 86400)),
                    *([] if key else ["-keyout", path + ".pem"]), "-out", path + ".crt"], check=True, capture_output=True)
    if key:
        with open(key) as f, open(path + ".pem", "w") as own:   # solo la clave: detrás va su certificado
            own.write(f.read().split("-----BEGIN CERTIFICATE-----")[0])
    with open(path + ".pem", "a") as f, open(path + ".crt") as crt:
        text = crt.read()
        f.write(text)
    return path + ".pem", text, hashlib.sha256(ssl.PEM_cert_to_DER_cert(text)).hexdigest()


class Other:
    """La otra máquina: una pasarela con su certificado y su demonio, con un código abierto."""

    def __init__(self, cert, code=CODE, answer=None, fingerprint=None, after=WELCOME):
        self.seen, self.code, self.answer, self.after = [], code, answer, after
        self.fingerprint = fingerprint or cert[2]
        self.gateway = Gateway(self.serve, cert[0])
        self.url, self.port = self.gateway.url, self.gateway.port

    def pair(self, nonce, proof):
        if not hmac.compare_digest(proof, mac(self.code, f"kintsugi-pair-1 client\n{self.fingerprint}\n{nonce}")):
            return REFUSED
        return json.dumps({"version": 1, "ok": True, "pair": "laptop", "token": TOKEN, "expires": EXPIRES,
                           "proof": mac(self.code, f"kintsugi-pair-1 server\n{self.fingerprint}\n{nonce}\n{TOKEN}")},
                          separators=(",", ":"))

    def serve(self, peer, n):
        peer.accept()
        first = peer.text()
        self.seen.append(first)
        if first == TOKEN:
            peer.say(self.after)
            while True:
                order = peer.text()
                self.seen.append(order)
                peer.say('{"version":1,"ok":true,"exists":true,"value":"far","key_version":1}')
        order, nonce, proof = first.split(" ")
        assert order == "pair" and re.fullmatch("[0-9a-f]{64}", nonce) and re.fullmatch("[0-9a-f]{64}", proof), first
        answer = self.answer(self, peer, nonce, proof) if self.answer else self.pair(nonce, proof)
        if answer is not None:
            peer.say(answer)


class Home:
    """Una carpeta de ajustes para el cliente."""

    def __init__(self, daemon, name):
        self.daemon = daemon
        self.config = os.path.join(daemon.work, "config-" + name)
        self.folder = os.path.join(self.config, "kintsugi", "remotes")
        self.env = {"XDG_CONFIG_HOME": self.config, "KINTSUGI_SOCKET": os.path.join(daemon.work, "none.sock")}

    def connect(self, host, *options, code=SHOWN, env=None):
        """(código de salida, stdout, stderr)"""
        r = subprocess.run([self.daemon.ctl, "remote", "connect", host, *options], input=code + "\n", capture_output=True,
                           env=dict(self.daemon.env, **self.env, **(env or {})), text=True, timeout=2 * PATIENCE, cwd=self.daemon.work)
        return r.returncode, r.stdout, r.stderr

    def files(self):
        return sorted(os.listdir(self.folder)) if os.path.isdir(self.folder) else []

    def saved(self, name):
        with open(os.path.join(self.folder, name + ".json")) as f:
            return json.load(f)

    def use(self, remote, *ops, env=None):
        return self.daemon.run(CLIENT, "--", *(ops or ["read:home.a"]), env=dict(self.env, KINTSUGI_REMOTE=remote, **(env or {})))[1]


def mode(path):
    return stat.S_IMODE(os.stat(path).st_mode)


def good(daemon, checks, certs):
    other, home = Other(certs["good"]), Home(daemon, "good")
    # Se mira el proceso mientras espera la respuesta: ni en sus argumentos ni en su entorno.
    looked = []
    def look(other, peer, nonce, proof):
        for pid in filter(str.isdigit, os.listdir("/proc")):
            try:
                with open(f"/proc/{pid}/cmdline", "rb") as f:
                    line = f.read()
                if b"connect" in line and str(other.port).encode() in line:
                    with open(f"/proc/{pid}/environ", "rb") as f:
                        looked.append((line, f.read()))
            except OSError:
                pass
        return other.pair(nonce, proof)
    other.answer = look
    os.umask(0o002)
    code, out, err = home.connect(f"127.0.0.1:{other.port}", "--json", code=SHOWN.lower())
    name = f"127.0.0.1-{other.port}"
    pem = os.path.join(home.folder, name + ".pem")
    checks("a good code", code == 0 and err == "" and json.loads(out) == {
        "ok": True, "name": name, "url": other.url, "token": TOKEN, "ca": pem, "expires": EXPIRES}, f"{code} {out} {err}")
    checks("what is saved", home.files() == [name + ".json", name + ".pem"] and home.saved(name) == {
        "url": other.url, "token": TOKEN, "ca": pem, "expires": EXPIRES}, home.files())
    with open(pem) as f:
        checks("the certificate is the one of the gateway", ssl.PEM_cert_to_DER_cert(f.read()) == ssl.PEM_cert_to_DER_cert(certs["good"][1]))
    checks("only your user reads it", mode(home.folder) == 0o700 and mode(pem) == 0o600
           and mode(os.path.join(home.folder, name + ".json")) == 0o600, oct(mode(home.folder)))
    hidden = [SHOWN, SHOWN.lower(), CODE, CODE.lower()]
    checks("the code is not in the arguments nor in the environment", looked and not any(
        c.encode() in line + env for line, env in looked for c in hidden), looked)
    checks("the code is never sent", not any(c in s for s in other.seen for c in hidden), other.seen)
    checks("after the code, the usual connection", other.seen[1:] == [TOKEN, "hello"], other.seen)

    out = home.use(name)
    checks("KINTSUGI_REMOTE=NAME", 'read => "far"' in out, out)
    out = home.use(name, env={"KINTSUGI_REMOTE_CA": "/nope.pem", "KINTSUGI_REMOTE_TOKEN": "b3RoZXI="})
    checks("a name uses only what is saved", 'read => "far"' in out, out)
    out = home.use(name, "read:home.a", "close", "connected")
    checks("daemon.close leaves it", "connected => false" in out, out)
    for wrong, message in [("../remotes/" + name, "nor the name of a saved connection"), ("..", "nor the name of a saved connection"),
                           (".new", "nor the name of a saved connection"), ("/etc/passwd", "nor the name of a saved connection"),
                           ("nobody", 'there is no saved connection called "nobody"')]:
        out = home.use(wrong)
        checks(f"KINTSUGI_REMOTE={wrong}", message in out and "read => null" in out, out)
    with open(os.path.join(home.folder, "broken.json"), "w") as f:
        f.write('{"url":')
    out = home.use("broken")
    checks("a saved connection that is not JSON", "cannot be read" in out and "read => null" in out, out)

    # El mismo nombre: con la misma dirección se reemplaza; con otra, no.
    os.chmod(home.folder, 0o755)
    code, out, err = home.connect(other.url, "--name", name, "--json")
    checks("the same address again", code == 0 and mode(home.folder) == 0o700, out + err)
    second = Other(certs["good"])
    before = home.saved(name)
    for options in (["--json"], []):
        code, out, err = home.connect(second.url, "--name", name, *options)
        checks(f"the name of another address {options}", code == 1 and "is already saved for " + other.url in out + err
               and home.saved(name) == before and not second.seen, out + err)
    code, out, err = home.connect(second.url, "--name", "den")
    checks("without --json", code == 0 and 'saved as "den"' in out and "KINTSUGI_REMOTE=den" in out and TOKEN not in out + err
           and "modules.use fileshare" in out, out + err)
    for wrong in ("../out", "a/b", ".hidden", "-x", "", "a" * 65, "ñ"):
        code, out, err = home.connect(second.url, "--name", wrong, "--json")
        checks(f"--name {wrong[:10]!r}", code == 1 and "invalid name" in json.loads(out)["error"], out + err)
    checks("nothing else was written", home.files() == sorted([name + ".json", name + ".pem", "broken.json", "den.json", "den.pem"])
           and os.listdir(home.config) == ["kintsugi"], home.files())
    checks("the gateways understood everything", not other.gateway.errors and not second.gateway.errors,
           other.gateway.errors + second.gateway.errors)

    # Cualquier programa, por el nombre y sin ver la clave.
    out = home.use("", "remotes", "connect:den", "read:home.a")
    checks("daemon.connect(NAME)", "connect => true" in out and 'read => "far"' in out, out)
    told = json.loads(next(l for l in out.splitlines() if l.startswith("remotes => "))[len("remotes => "):])
    checks("daemon.remotes", [(r["name"], r["url"], r["usable"]) for r in told] == [
        (name, other.url, True), ("broken", "", False), ("den", second.url, True)], told)
    checks("daemon.remotes never gives the token", TOKEN not in out and all(set(r) <= {"name", "url", "expires", "usable"} for r in told), out)
    out = home.use("", "connect:den|" + TOKEN)
    checks("a name takes no token", "already has its token" in out and "connect => false" in out, out)
    out = home.use("", "connect:nobody")
    checks("a name that is not saved", 'no saved connection called "nobody"' in out and "connect => false" in out, out)
    r = subprocess.run([daemon.ctl, "remote", "check", "den"], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                       env=dict(daemon.env, **home.env), timeout=2 * PATIENCE, cwd=daemon.work)
    checks("remote check NAME", r.returncode == 0 and "Connected to den" in r.stdout and TOKEN not in r.stdout + r.stderr, r.stdout + r.stderr)

    # Otro certificado en la misma dirección, después: el guardado ya no vale.
    out = home.use("den")
    checks("den works", 'read => "far"' in out, out)
    changed = Other(certs["other"])
    data = home.saved("den")
    with open(os.path.join(home.folder, "den.json"), "w") as f:
        json.dump(dict(data, url=changed.url), f)
    out = home.use("den")
    checks("later, another certificate", "is not trusted" in out and "read => null" in out and not changed.seen, out)


def renewed(daemon, checks, certs):
    """Con la misma clave vale el certificado nuevo, sin otro código; y uno caducado solo sirve para renovarlo."""
    home, other = Home(daemon, "renewed"), Other(certs["good"])
    home.connect(other.url, "--name", "den", "--json")
    key = certs["good"][0]
    names = "IP:127.0.0.1"

    def point(cert):
        now = Other(cert)
        data = home.saved("den")
        with open(os.path.join(home.folder, "den.json"), "w") as f:
            json.dump(dict(data, url=now.url), f)
        return now
    point(certificate(daemon.work, "again", names, key=key))
    out = home.use("den")
    checks("renewed with the same key", 'read => "far"' in out, out)
    now = point(certificate(daemon.work, "moved", "IP:192.168.1.20", key=key))
    out = home.use("den")
    checks("the same key, but for another address", "is not trusted" in out and "read => null" in out and not now.seen, out)
    now = point(certificate(daemon.work, "expired", names, key=key, days=-1))
    out = home.use("den")
    checks("expired", "expired: renew it" in out and "remote renew" in out and "read => null" in out and not now.seen, out)
    renew = lambda: subprocess.run([daemon.ctl, "remote", "renew", "den"], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                                   env=dict(daemon.env, **home.env), timeout=2 * PATIENCE, cwd=daemon.work)
    r = renew()
    checks("an expired one is only for asking for another", r.returncode == 1 and now.seen[:2] == [TOKEN, 'admin change ["gateway-renew","same-key"]'],
           f"{r.stdout} {r.stderr} {now.seen}")
    now = point(certificate(daemon.work, "expired-other", names, days=-1))
    r = renew()
    checks("expired and with another key, nothing is sent", r.returncode == 1 and not now.seen, f"{r.stderr} {now.seen}")
    for words in ([], ["den", "x"], ["--nope"], ["nobody"]):
        r = subprocess.run([daemon.ctl, "remote", "renew", *words], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           env=dict(daemon.env, **home.env), timeout=2 * PATIENCE, cwd=daemon.work)
        checks(f"remote renew {words}", r.returncode == 1, r.stdout + r.stderr)


def bad(daemon, checks, certs):
    """(qué, la otra máquina, dirección, código, mensaje, ¿llegó a emparejar?)"""
    cert = certs["good"]
    lie = lambda o, p, nonce, proof: o.pair(nonce, mac(o.code, f"kintsugi-pair-1 client\n{o.fingerprint}\n{nonce}"))
    def changed(**parts):
        def answer(o, peer, nonce, proof):
            return json.dumps(dict(json.loads(o.pair(nonce, proof)), **parts), separators=(",", ":"))
        return answer
    refused, proof = "the code is wrong, was already used or expired", "could not prove that it knows the code"
    cases = [
        ("a wrong code", Other(cert, "K7QF2M9X4TRC8WPE"), SHOWN, refused),
        ("a false PROOF_S", Other(cert, answer=changed(proof="0" * 64)), SHOWN, proof),
        ("PROOF_S of another token", Other(cert, answer=changed(token="QUFB")), SHOWN, proof),
        ("a short PROOF_S", Other(cert, answer=changed(proof="")), SHOWN, proof),
        ("no PROOF_S", Other(cert, answer=lambda *_: '{"ok":true,"token":"QUFB"}'), SHOWN, proof),
        ("a token that is not base64", Other(cert, answer=changed(token="../x")), SHOWN, proof),
        # En medio, con otro certificado: pasa los mensajes a la de verdad, o miente.
        ("another certificate in the middle", Other(certs["other"], fingerprint=cert[2]), SHOWN, refused),
        ("in the middle, with an answer for the real certificate", Other(certs["other"], fingerprint=cert[2], answer=lie), SHOWN, proof),
        ("in the middle, without knowing the code", Other(certs["other"], "K7QF2M9X4TRC8WPE", answer=lie), SHOWN, proof),
        ("a refusal without a message", Other(cert, answer=lambda *_: '{"ok":false}'), SHOWN, "update Kintsugi there"),
        ("a gateway from before the codes", Other(cert, answer=lambda *_: '{"ok":false,"code":"invalid_token","error":"no signature"}'),
         SHOWN, "update Kintsugi there"),
        ("too many attempts", Other(cert, answer=lambda *_: '{"ok":false,"code":"limit","error":"too many attempts"}'), SHOWN, "too many attempts"),
        ("no daemon, and it takes 11 s", Other(cert, answer=lambda *_: time.sleep(11) or '{"ok":false,"code":"no_daemon","error":"the daemon is not running"}'),
         SHOWN, "the daemon is not running"),
        ("orders for the terminal", Other(cert, answer=lambda *_: '{"ok":false,"error":"\x1b[2Jx"}'), SHOWN, " [2Jx"),
        ("closed without an answer", Other(cert, answer=lambda *_: None), SHOWN, "the gateway closed the connection"),
        ("no answer", Other(cert, answer=lambda *_: time.sleep(PATIENCE)), SHOWN, "did not answer in time"),
        ("not a code", Other(cert), "K7QF-2M9X-4TRC-8WP0", "that is not a code"),
        ("a longer code", Other(cert), SHOWN + "2", "that is not a code"),
        ("nothing", Other(cert), "", "that is not a code"),
        ("a certificate for another address", Other(certs["address"]), SHOWN, "is not for the address 127.0.0.1"),
    ]
    def one(i):
        what, other, code, message = cases[i]
        home = Home(daemon, f"bad{i}")
        return home, home.connect(other.url, "--name", "den", "--json", code=code)
    with ThreadPoolExecutor(6) as pool:
        for (what, other, code, message), (home, (status, out, err)) in zip(cases, pool.map(one, range(len(cases)))):
            try:
                answer = json.loads(out)
            except ValueError:
                answer = {}
            checks(what, status == 1 and answer.get("ok") is False and message in answer.get("error", "") and err == ""
                   and set(answer) == {"ok", "error"}, f"{status} {out} {err}")
            checks("  nothing is saved", home.files() == [], home.files())
            sent = len(other.seen)
            checks("  the token is not used", TOKEN not in other.seen and sent == (0 if message in ("that is not a code", "is not for the address 127.0.0.1") else 1), other.seen)
            if other.gateway.errors:
                checks("  the gateway understood it", False, other.gateway.errors)


def rest(daemon, checks, certs):
    home, other = Home(daemon, "rest"), Other(certs["good"])
    for wrong in (f"ws://127.0.0.1:{other.port}/", f"http://127.0.0.1:{other.port}/", f"WS://127.0.0.1:{other.port}/"):
        code, out, err = home.connect(wrong, "--json")
        checks("not valid: " + wrong.split(":")[0], code == 1 and "only works with wss://" in out, out + err)
    for wrong in ("127.0.0.1:99999", "a b", "[::1", "127.0.0.1:x", "home@evil"):
        code, out, err = home.connect(wrong, "--name", "x", "--json")
        checks("not valid: " + wrong, code == 1 and "invalid address" in out, out + err)
    code, out, err = home.connect("127.0.0.1", SHOWN)
    checks("the code as an argument", code == 1 and "the code is not an argument" in err and SHOWN not in out + err, out + err)
    code, out, err = home.connect("127.0.0.1", "--nope")
    checks("an option that does not exist", code == 1 and "unknown option" in err, out + err)
    checks("nobody was called", not other.seen and home.files() == [], other.seen)

    # Se guardó, pero el token no entra (lo quitaron justo entonces): se dice, y no es un éxito.
    late = Other(certs["good"], after='{"ok":false,"code":"revoked","error":"the token was removed"}')
    code, out, err = home.connect(late.url, "--name", "late", "--json")
    checks("saved, but it does not connect", code == 1 and 'saved as \\"late\\", but it does not connect: the token was removed' in out, out + err)

    # Un certificado que firma otro (una autoridad): se fía de ese, no de quien lo firma.
    signed = Other(certs["signed"])
    code, out, err = home.connect(signed.url, "--name", "signed", "--json")
    checks("a certificate signed by another", code == 0 and 'read => "far"' in home.use("signed"), out + err)


def terminal(daemon, checks, certs):
    """En una terminal: el código no se ve, y reemplazar se pregunta antes de pedirlo."""
    other, home = Other(certs["good"]), Home(daemon, "terminal")
    def talk(*steps):
        """steps: (lo que se espera leer, lo que se escribe)"""
        pid, fd = pty.fork()
        if pid == 0:
            os.execve(daemon.ctl, [daemon.ctl, "remote", "connect", other.url, "--name", "den"], dict(daemon.env, **home.env))
        text, end = "", time.monotonic() + PATIENCE
        steps, code = list(steps), None
        while time.monotonic() < end:
            if select.select([fd], [], [], 0.2)[0]:
                try:
                    data = os.read(fd, 4096)
                except OSError:
                    break
                if not data:
                    break
                text += data.decode(errors="replace")
            if steps and steps[0][0] in text:
                os.write(fd, steps.pop(0)[1])
        _, status = os.waitpid(pid, 0)
        os.close(fd)
        return os.waitstatus_to_exitcode(status), text
    code, text = talk(("Code (from", b"K7QF-2M9X-4TRC-8WPX\x7fD\n"))
    checks("typed", code == 0 and 'saved as "den"' in text, text)
    checks("what is typed is not shown", "2M9X" not in text, text)
    code, text = talk(("Replace it? [y/N]", b"n\n"))
    checks("no to replacing", code == 1 and "Code (from" not in text, text)
    code, text = talk(("Replace it? [y/N]", b"y\n"), ("Code (from", SHOWN.encode() + b"\n"))
    checks("yes to replacing", code == 0 and 'saved as "den"' in text, text)
    calls = len(other.seen)
    code, text = talk(("Replace it? [y/N]", b"y\n"), ("Code (from", b"K7QF\x03"))
    checks("Ctrl+C", code == 1 and len(other.seen) == calls and home.files() == ["den.json", "den.pem"], text)


def run(daemon, checks, _):
    if not shutil.which("openssl"):
        print("skipped: there is no openssl to make certificates")
        sys.exit(77)
    ca = certificate(daemon.work, "authority", "DNS:authority")
    certs = {"good": certificate(daemon.work, "good", "IP:127.0.0.1"),
             "other": certificate(daemon.work, "other", "IP:127.0.0.1"),
             "address": certificate(daemon.work, "address", "DNS:home,IP:192.168.1.20"),
             "signed": certificate(daemon.work, "signed", "IP:127.0.0.1", ca[0])}
    good(daemon, checks, certs)
    renewed(daemon, checks, certs)
    bad(daemon, checks, certs)
    rest(daemon, checks, certs)
    terminal(daemon, checks, certs)


if __name__ == "__main__":
    main("connect", run)
