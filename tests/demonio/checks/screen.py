"""Apps en la pantalla de un equipo sin escritorio (daemon.screen): solo si se encendió en el propio equipo, solo
una app instalada, y con screen.show en el módulo y en quien lo llama. La lanza kintsugi-installer screen, que lo
comprueba por su cuenta aunque el demonio mienta. Aquí la app no dibuja: solo se ve si corre y qué puede.

uso: screen.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import json, os, signal, socket, subprocess, time
from access import enter, token
from harness import main, until
from pairing import start

LIGHTS = """!# module
!# export screen, said, hear
!# permission screen.show "board"
!# permission screen.show "broken"
!# permission screen.show "lights"
!# import "daemon"
var said = [];
function screen(op, app) { return daemon.screen(op, app); }
function hear(text) { said.push(text); return true; }
"""
WEAK = """!# module
!# export screen
!# import "daemon"
function screen(op, app) { return daemon.screen(op, app); }
"""
BOARD = """!# app
!# permission state.write "wall.*"
!# import "daemon"
!# import "fs"
!# connect "lights" in lights
lights.hear("hello");
daemon.set("wall.text", "shown");
lights.hear("wrote " + fs.write(env("KINTSUGI_DATA") + "/escaped", "x"));
while (true) { await wait(0.2); }
"""
BROKEN = """!# app
console.stderr("no screen here");
exit(3);
"""


class Helper:
    """El ayudante sin el demonio delante."""

    def __init__(self, daemon):
        self.sock, his = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.sock.settimeout(30)
        self.process = subprocess.Popen(
            ["sh", "-c", f'exec "$0" --data "$1" screen "" 3<&{his.fileno()}', daemon.env["KINTSUGI_INSTALLER"], daemon.data],
            env=daemon.env, pass_fds=(his.fileno(),), stdin=subprocess.DEVNULL)
        his.close()

    def ask(self, *parts):
        self.sock.send(b"".join(p.encode() + b"\0" for p in parts))
        return self.sock.recv(8192).decode()

    def close(self):
        self.sock.close()
        return self.process.wait(30)


def alive(pid):
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError:
        return False


def run(daemon, checks, options):
    daemon.kintsugid = options[0]
    start(daemon)
    for name, text in (("lights", LIGHTS), ("weak", WEAK), ("board", BOARD), ("broken", BROKEN)):
        daemon.write(name + ".pz", text)
        code, out = daemon.run("daemon", "install", name + ".pz", "--yes")
        checks("install " + name, code == 0, out)
    can = token(daemon, "sofa", "--allow", "modules.use *", "--allow", "screen.show board", "--allow", "screen.show broken",
                "--allow", "screen.show lights")
    cannot = token(daemon, "guest", "--allow", "modules.use *")

    def ask(c, op, app="board", module="lights"):
        r = c.ask(f"module_call {module} screen " + json.dumps([op, app]))
        return r.get("value") if r.get("ok") else r

    c, _ = enter(daemon, can)
    off = ask(c, "show")
    checks("off until it is turned on here", off["ok"] is False and "access screen on" in off["error"], off)
    checks("and it says so", ask(c, "status")["enabled"] is False)
    code, out = daemon.run("access", "screen", "on", "--yes")
    checks("it is turned on with kintsugictl", code == 0 and "restart the daemon" in out, out)
    late = ask(c, "show")
    checks("it needs the daemon to start again, and says so", late["ok"] is False and "restart the daemon there" in late["error"], late)
    daemon.stop()
    daemon.start("no", "--gateway-user", str(os.getuid() + 1))   # desde aquí, polkit dice que no a todo
    c, _ = enter(daemon, can)
    g, _ = enter(daemon, cannot)

    denied = lambda r, who: r.get("ok") is False and f"{who} has no permission to use the screen" in r["error"]
    checks("who has no screen.show cannot", denied(ask(g, "show"), "guest"), ask(g, "show"))
    checks("nor a module without it", denied(ask(c, "show", module="weak"), "weak"))
    checks("nor see it", denied(ask(g, "status"), "guest"))
    checks("nothing is running", ask(c, "status") == {"enabled": True, "showing": False, "busy": False, "error": None}, ask(c, "status"))
    r = ask(c, "show", "lights")
    checks("a module is not an app", r["ok"] is False and "no installed app" in r["error"], r)
    code, out = daemon.run("run", "board")
    checks("by hand, that app needs the password", code != 0, out)

    shown = ask(c, "show")
    checks("the app is shown", shown == {"ok": True}, shown)
    said = lambda: c.ask("module_get lights said").get("value")
    checks("with its permissions, without asking", until(lambda: len(said() or []) == 2), (said(), daemon.log()[-1500:]))
    checks("it cannot write in the folders of the daemon", said()[-1] == "wrote false" and not os.path.exists(daemon.data + "/escaped"), said())
    checks("it is showing", ask(c, "status")["showing"] and ask(c, "status", "broken")["busy"])
    checks("showing it again changes nothing", ask(c, "show") == {"ok": True})
    r = ask(c, "show", "broken")
    checks("one at a time", r["ok"] is False and "board is already" in r["error"], r)
    checks("it is taken away", ask(c, "clear") == {"ok": True} and not ask(c, "status")["showing"])
    checks("and again", ask(c, "clear") == {"ok": True})

    checks("one that fails", ask(c, "show", "broken") == {"ok": True})
    checks("says why", until(lambda: "no screen here" in (ask(c, "status", "broken")["error"] or "")), ask(c, "status", "broken"))
    entries = [json.loads(l) for l in open(os.path.join(daemon.data, "audit.log"))]
    checks("it is in the log", any(e["action"] == "screen.show" and e["target"] == "board" and e["who"] == "remote.sofa" and e["done"]
                                   for e in entries) and any(e["action"] == "screen.show" and not e["done"] for e in entries), entries[-5:])

    ask(c, "show")
    until(lambda: len(said() or []) >= 4)
    daemon.stop()
    left = subprocess.run(["pgrep", "-f", "--", " --app board"], capture_output=True, text=True).stdout.split()
    checks("it ends with the daemon", not any(alive(p) for p in left), left)

    # El ayudante no se fía del demonio.
    h = Helper(daemon)
    checks("the helper: only what is installed", h.ask("show", "nothing").startswith("Ethere is no installed app"))
    checks("nor a path", h.ask("show", "../x") == "Einvalid name")
    checks("nor other orders", h.ask("run", "board")[0] == "E")
    r = h.ask("show", "board")
    checks("it says the PID", r[0] == "S" and alive(r[1:]), r)
    pid = int(r[1:])
    checks("one at a time, too", h.ask("show", "broken")[0] == "E")
    checks("and takes it away", h.ask("clear") == "K" and not alive(pid))
    r = h.ask("show", "board")
    h.process.send_signal(signal.SIGKILL)
    h.process.wait()
    checks("if the helper dies, so does the app", until(lambda: not alive(r[1:]), 10))
    kbc = os.path.join(daemon.data, "scripts", "board.kbc")
    os.chmod(kbc, 0o644)
    with open(kbc, "ab") as f:
        f.write(b"x")
    h = Helper(daemon)
    checks("nor something changed by hand", "not what was installed" in h.ask("show", "board"))
    access = os.path.join(daemon.data, "access.json")
    serial = str(json.load(open(access))["serial"])
    subprocess.run([daemon.env["KINTSUGI_INSTALLER"], "--data", daemon.data, "access-screen", serial, "off"],
                   env=daemon.env, check=True, stdout=subprocess.DEVNULL)
    checks("turning it off works at once", "are off" in h.ask("show", "broken"))
    checks("the helper ends well", h.close() == 0)


if __name__ == "__main__":
    main("screen", run)
