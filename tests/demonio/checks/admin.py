"""Administrar un equipo desde otro (`admin`): solo con el permiso admin, solo si se encendió
en el propio equipo, y con el ayudante de root (kintsugi-installer serve) comprobándolo todo por
su cuenta, aunque el demonio mienta.

uso: admin.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import base64, json, os, socket, subprocess
from access import enter, token
from harness import main, until
from pairing import start


def serial(daemon):
    return str(json.load(open(os.path.join(daemon.data, "access.json")))["serial"])


def change(c, *order):
    return c.ask("admin change " + json.dumps(list(order)))


class Helper:
    """El ayudante sin el demonio delante: lo que podría pedirle uno que mienta."""

    def __init__(self, daemon):
        mine, his = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.sock = mine
        self.sock.settimeout(30)
        fd = his.fileno()
        self.process = subprocess.Popen(
            ["sh", "-c", f'exec "$0" --data "$1" serve 3<&{fd}', daemon.env["KINTSUGI_INSTALLER"], daemon.data],
            env=daemon.env, pass_fds=(fd,), stdin=subprocess.DEVNULL)
        his.close()

    def ask(self, *parts, raw=None):
        self.sock.send(raw if raw is not None else b"".join(p.encode() + b"\0" for p in parts))
        r = self.sock.recv(8192).decode()
        return r[:1] == "0", r[1:]

    def close(self):
        self.sock.close()
        return self.process.wait(30)


def run(daemon, checks, options):
    daemon.kintsugid = options[0]
    start(daemon)
    daemon.install("ticker")
    boss = token(daemon, "boss", "--allow", "admin")
    weak = token(daemon, "weak", "--allow", "scripts.view", "--allow", "scripts.control *", "--allow", "system.view")
    token(daemon, "other", "--allow", "state.read home.*")

    c, _ = enter(daemon, boss)
    w, _ = enter(daemon, weak)
    seen = c.ask("admin access")["access"]
    checks("an admin sees who can enter", [p["name"] for p in seen["people"]] == ["boss", "other", "weak"] and not seen["changes"]
           and seen["people"][0]["permissions"] == [{"permission": "admin", "scope": ""}], seen)
    checks("and who is connected", sorted(p["name"] for p in c.ask("admin people")["people"]) == ["boss", "weak"])
    checks("and the log", any(e["target"] == "weak" for e in c.ask("admin audit 20")["entries"]))
    for what in ("access", "people", "audit", "change []"):
        checks(f"without admin, no: {what}", w.ask("admin " + what)["code"] == "no_permission")
    with daemon.connect() as d:
        d.ask("request scripts.view")
        r = d.ask("admin access")
        checks("not for a program of this computer", r["ok"] is False, r)

    checks("off until it is turned on here", change(c, "access-disable", serial(daemon), "other")["code"] == "admin_off")
    code, out = daemon.run("access", "admin", "on", "--yes")
    checks("it is turned on with kintsugictl", code == 0 and "boss" in out, out)
    checks("and it needs the daemon to start again", change(c, "access-disable", serial(daemon), "other")["code"] == "admin_off")
    daemon.stop()
    start(daemon)
    c, _ = enter(daemon, boss)
    w, _ = enter(daemon, weak)
    checks("then it says that it can change things", c.ask("admin access")["access"]["changes"])

    person = lambda name: next((p for p in c.ask("admin access")["access"]["people"] if p["name"] == name), None)
    s = serial(daemon)
    r = change(c, "access-disable", s, "other")
    checks("disable", r["ok"] and person("other")["enabled"] is False, r)
    r = change(c, "access-enable", s, "other")
    checks("with an old list, no", not r["ok"] and "meanwhile" in r["error"], r)
    checks("a list", change(c, "access-permissions", serial(daemon), "other", "scripts.view", "-")["ok"]
           and person("other")["own"] == [{"permission": "scripts.view", "scope": ""}])
    checks("a group", change(c, "access-group", serial(daemon), "crew", "system.view", "-")["ok"]
           and change(c, "access-groups", serial(daemon), "weak", "crew")["ok"] and person("weak")["groups"] == ["crew"])
    checks("the permissions of a script", change(c, "permissions", "ticker", "state.read", "home.*")["ok"]
           and '"home.*"' in daemon.run("permissions", "ticker", "--json")[1])
    log = lambda: c.ask("admin audit 50")["entries"]
    checks("the log says who, from where", until(lambda: any(e["action"] == "access.disable" and e["who"] == "remote.boss" for e in log()))
           and any(e["action"] == "permissions" and e["who"] == "remote.boss" and e["target"] == "ticker" for e in log()), log())

    for order in (("access-disable", serial(daemon), "boss"), ("access-permissions", serial(daemon), "boss", "scripts.view", "-"),
                  ("access-groups", serial(daemon), "boss", "crew"), ("remote-remove", "boss")):
        r = change(c, *order)
        checks(f"not on itself: {order[0]}", not r["ok"] and "own access" in r["error"], r)
    for order in (("install", "evil"), ("access-users", serial(daemon), "on"), ("access-share", serial(daemon), "/home", "read", "visible"),
                  ("access-admin", serial(daemon), "on"), ("gateway-off", "x"), ("gateway-setup", "x"),
                  ("gateway-renew", "new-key"), ("--data", "/"), ("serve", "x")):
        r = change(c, *order)
        checks(f"only on that computer: {order[0]}", not r["ok"] and "only be done on that computer" in r["error"], r)
    r = change(c, "remote-add", "evil", "60", "admin", "-")   # tiene su propio interruptor: users.py
    checks("nor a new computer, until it is turned on", not r["ok"] and "users remote on" in r["error"], r)
    checks("a script does not get memory.*", not change(c, "permissions", "ticker", "memory.read", "*")["ok"])
    checks("a name is not a path", not change(c, "remove", "../ticker")["ok"] and not change(c, "remote-remove", "../remote/other")["ok"])
    checks("what is badly written", all(c.ask("admin change " + x)["code"] == "usage" for x in ("", "{}", "[]", '["remove"]', '["remove",1]', "[")))

    # Quien es admin por un grupo no puede quitárselo a sí mismo cambiando el grupo.
    change(c, "access-group", serial(daemon), "chiefs", "admin", "-")
    change(c, "access-groups", serial(daemon), "other", "chiefs")
    o_token = token(daemon, "other")
    o, _ = enter(daemon, o_token)
    r = change(o, "access-group-remove", serial(daemon), "chiefs")
    checks("nor through its group", not r["ok"] and "own access" in r["error"], r)

    # El ayudante, sin fiarse del demonio.
    h = Helper(daemon)
    ok = lambda *a: h.ask(*a)[0]
    raw = base64.b64decode(boss)
    forged = base64.b64encode(raw.replace(b'"boss"', b'"weak"')).decode()
    order = ("access-disable", serial(daemon), "weak")
    checks("helper: a key without the permission", not ok(weak, *order))
    checks("helper: a forged key", not ok(forged, *order) and not ok("", *order) and not ok("x", *order))
    checks("helper: nonsense", not h.ask(raw=b"x")[0] and not h.ask(raw=b"\0" * 5000)[0] and not ok(boss))
    checks("helper: what is not in the list", not ok(boss, "install", "x") and not ok(boss, "access-admin", serial(daemon), "off"))
    checks("helper: it still works", ok(boss, *order))
    checks("a removed admin", change(c, "remote-remove", "other")["ok"] and not ok(o_token, "access-enable", serial(daemon), "weak"))
    daemon.run("access", "disable", "boss", "--yes")
    checks("a disabled admin", not ok(boss, "access-enable", serial(daemon), "weak"))
    daemon.run("access", "enable", "boss", "--yes")
    checks("and enabled again", ok(boss, "access-enable", serial(daemon), "weak"))
    checks("off works at once", daemon.run("access", "admin", "off", "--yes")[0] == 0 and not ok(boss, "access-disable", serial(daemon), "weak"))
    c, _ = enter(daemon, boss)
    r = change(c, "access-disable", serial(daemon), "weak")
    checks("also through the daemon", not r["ok"] and not c.ask("admin access")["access"]["changes"], r)
    checks("the helper ends with the daemon", h.close() == 0)


if __name__ == "__main__":
    main("admin", run)
