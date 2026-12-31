"""Las cuentas de Linux (kintsugictl users, access-user-*) y añadir usuarios desde otro equipo, que tiene su
propio interruptor. Con useradd y compañía de verdad, pero en un sistema de mentira: DATOS/root (--prefix).

uso: users.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import json, os, re, shutil, stat, subprocess, sys
from access import enter, token
from admin import Helper, change, serial
from harness import main, until
from pairing import pair, start

SECRET = "a-Long:pass word"   # con lo que podría confundir a quien la lee


def run(daemon, checks, options):
    if not all(shutil.which(t, path="/usr/sbin:/usr/bin:/sbin:/bin") for t in ("useradd", "usermod", "userdel", "chpasswd")):
        print("skipped: needs useradd, usermod, userdel and chpasswd")
        sys.exit(77)
    root = os.path.join(daemon.data, "root")
    os.makedirs(os.path.join(root, "etc", "sudoers.d"))
    os.makedirs(os.path.join(root, "home"))
    me = subprocess.check_output(["id", "-un"], text=True).strip()
    files = {"passwd": f"root:x:0:0::/root:/bin/sh\n{me}:x:1000:1000:Me,,,:/home/{me}:/bin/sh\ndev:x:1001:1001::/home/dev:/bin/sh\n"
                       "named:x:1002:1002::/home/named:/bin/sh\nmail:x:8:8::/:/bin/sh\n",
             "group": f"root:x:0:\nwheel:x:998:{me}\ndocker:x:997:dev\naudio:x:996:named\n{me}:x:1000:\ndev:x:1001:\nnamed:x:1002:\n",
             "shadow": f"root:!:20000::::::\n{me}:!:20000::::::\ndev:!:20000::::::\nnamed:!:20000::::::\n", "gshadow": "",
             "login.defs": "ENCRYPT_METHOD SHA512\nUSERGROUPS_ENAB yes\nUID_MIN 1000\nUID_MAX 60000\n",
             "sudoers.d/extra": "named ALL=(ALL) ALL\n"}
    for name, text in files.items():
        with open(os.path.join(root, "etc", name), "w") as f:
            f.write(text)
    line = lambda file, name: next((l.split(":") for l in open(os.path.join(root, "etc", file)).read().splitlines() if l.startswith(name + ":")), None)

    def ctl(*words, password=None):
        r = subprocess.run([daemon.ctl, "users", *words], env=daemon.env, cwd=daemon.work, input=(password or "") + "\n",
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
        return r.returncode, r.stdout
    users = lambda: {u["name"]: u for u in json.loads(ctl("list", "--json")[1])}

    # --- En el propio equipo
    checks("only the people", sorted(users()) == sorted([me, "dev", "named"]) and users()[me]["full_name"] == "Me", users())
    checks("who is an admin, and who is ordinary", users()[me]["admin"] and not users()[me]["ordinary"] and not users()["dev"]["ordinary"]
           and users()["named"]["ordinary"], users())
    code, out = ctl("add", "ana", "--full-name", "Ana Díaz", "--yes", password=SECRET)
    checks("add", code == 0 and users()["ana"] == {"name": "ana", "full_name": "Ana Díaz", "admin": False, "ordinary": True, "locked": False}, out)
    home = os.path.join(root, "home", "ana")
    checks("its folder is only its own", stat.S_IMODE(os.stat(home).st_mode) == 0o700)
    first = line("shadow", "ana")[1]
    checks("it has a password, kept as a hash", first.startswith("$") and "pass" not in first)
    code, out = ctl("add", "ana", "--yes", password=SECRET)
    checks("not twice", code == 1 and "already" in out, out)
    for name in ("Ana", "a:b", "../x", "9a", "a" * 33, "kintsugi-gateway", "mail"):
        checks(f"not a name: {name}", ctl("add", name, "--yes", password=SECRET)[0] == 1 and (name == "mail" or line("passwd", name) is None))
    checks("a short password", ctl("add", "eve", "--yes", password="short")[0] == 1 and line("passwd", "eve") is None)
    checks("a full name that breaks the file", ctl("add", "eve", "--full-name", "x:0:0", "--yes", password=SECRET)[0] == 1 and line("passwd", "eve") is None)
    checks("another password", ctl("password", "ana", password="another one")[0] == 0 and line("shadow", "ana")[1] not in (first, "!"))
    checks("lock", ctl("lock", "ana", "--yes")[0] == 0 and users()["ana"]["locked"] and line("shadow", "ana")[1].startswith("!") and line("shadow", "ana")[7] == "1")
    checks("a password does not unlock it here", ctl("password", "ana", password=SECRET)[0] == 0 and users()["ana"]["locked"] and line("shadow", "ana")[7] == "1")
    checks("unlock", ctl("unlock", "ana", "--yes")[0] == 0 and not users()["ana"]["locked"] and line("shadow", "ana")[1].startswith("$") and line("shadow", "ana")[7] == "")
    checks("admin on", ctl("admin", "ana", "on", "--yes")[0] == 0 and users()["ana"]["admin"] and line("group", "wheel")[3] == me + ",ana")
    checks("admin off", ctl("admin", "ana", "off", "--yes")[0] == 0 and not users()["ana"]["admin"] and line("group", "wheel")[3] == me)
    for order in (("lock", me), ("remove", me), ("admin", me, "off")):
        code, out = ctl(*order, "--yes")
        checks(f"not on yourself: {order[0]}", code == 1 and "your own" in out, out)
    checks("nobody else", ctl("lock", "root", "--yes")[0] == 1 and ctl("lock", "mail", "--yes")[0] == 1 and ctl("lock", "nobody-here", "--yes")[0] == 1)
    checks("remove", ctl("remove", "ana", "--yes")[0] == 0 and "ana" not in users() and line("group", "ana") is None)
    checks("its folder stays", os.path.isdir(home))
    code, out = ctl("add", "ana", "--yes", password=SECRET)
    checks("and nobody else gets it", code == 1 and "already a folder" in out and line("passwd", "ana") is None, out)
    os.rename(home, home + ".old")

    # --- Desde otro equipo
    code, out = ctl("remote", "on", "--yes")
    checks("it needs access admin on", code == 1 and "access admin on" in out, out)
    boss = None
    start_two = options[0]
    daemon.kintsugid = start_two
    start(daemon)
    boss = token(daemon, "boss", "--allow", "admin")
    weak = token(daemon, "weak", "--allow", "scripts.view")
    daemon.run("access", "admin", "on", "--yes")
    daemon.stop()
    start(daemon)
    c, _ = enter(daemon, boss)
    w, _ = enter(daemon, weak)
    s = lambda: serial(daemon)
    checks("an admin sees the users", [u["name"] for u in c.ask("admin users")["users"]] == [me, "dev", "named"])
    checks("without admin, no", w.ask("admin users")["code"] == "no_permission")
    orders = lambda: (("remote-add", "tablet", "3600", "scripts.view", "-"), ("access-user-add", s(), "bob", "Bob", SECRET), ("access-user-password", s(), "named", SECRET),
                      ("access-user-lock", s(), "named"), ("access-user-remove", s(), "named"))
    for order in orders():
        r = change(c, *order)
        checks(f"off until it is turned on here: {order[0]}", not r["ok"] and "users remote on" in r["error"], r)
    checks("and it says so", c.ask("admin access")["access"]["new_users"] is False)
    checks("turn it on", ctl("remote", "on", "--yes")[0] == 0 and until(lambda: c.ask("admin access")["access"]["new_users"]))

    r = change(c, "access-user-add", s(), "bob", "Bob", SECRET)
    checks("a user from there", r["ok"] and any(u["name"] == "bob" and u["ordinary"] for u in c.ask("admin users")["users"]) and line("shadow", "bob")[1].startswith("$"), r)
    before = line("shadow", "bob")[1]
    checks("its password", change(c, "access-user-password", s(), "bob", "another one")["ok"] and line("shadow", "bob")[1] != before)
    checks("lock and unlock it", change(c, "access-user-lock", s(), "bob")["ok"] and line("shadow", "bob")[7] == "1" and change(c, "access-user-unlock", s(), "bob")["ok"])
    for name, why in ((me, "an admin"), ("dev", "docker"), ("named", "sudoers")):
        same = line("shadow", name)
        for order in (("access-user-password", s(), name, SECRET), ("access-user-lock", s(), name), ("access-user-remove", s(), name)):
            r = change(c, *order)
            checks(f"never who can be root ({why}): {order[0]}", not r["ok"] and "on that computer" in r["error"] and line("shadow", name) == same, r)
    for order in (("access-user-admin", s(), "bob", "on"), ("access-users", s(), "on")):
        r = change(c, *order)
        checks(f"only on that computer: {order[0]}", not r["ok"] and "only be done on that computer" in r["error"], r)
    r = change(c, "access-user-lock", "0", "bob")
    checks("with an old list, no", not r["ok"] and "meanwhile" in r["error"], r)
    for order in (("access-user-password", s(), "bob"), ("access-user-password", s()), ("access-user-add", s(), SECRET), ("access-user-password", s(), "bob", "x")):
        checks(f"what is badly written: {len(order)} {order[0]}", not change(c, *order)["ok"])
    checks("remove it", change(c, "access-user-remove", s(), "bob")["ok"] and line("passwd", "bob") is None)

    # Otro equipo, con un código: la llave no se la da a quien lo pide.
    r = change(c, "remote-add", "tablet", "3600", "scripts.view", "-")
    checks("a computer from there: a code, not the key", r["ok"] and re.fullmatch(r"(\w{4}-){3}\w{4}", r["code"]) and r["seconds"] == 600 and "token" not in r and len(json.dumps(r)) < 120, r)
    got = pair(daemon, r["code"])
    tablet = next((x for x in ([got] if isinstance(got, dict) else got) if isinstance(x, (dict, str)) and "token" in x), None)
    tablet = json.loads(tablet) if isinstance(tablet, str) else tablet
    checks("the code gives it", tablet is not None and tablet["pair"] == "tablet", got)
    t, hello = enter(daemon, tablet["token"])
    checks("and it enters with what was chosen", hello["ok"] and [p["permission"] for p in hello["permissions"]] == ["scripts.view"], hello)
    r = change(c, "remote-add", "boss", "3600")
    checks("not another key for itself", not r["ok"] and "own access" in r["error"], r)

    log = lambda: c.ask("admin audit 100")["entries"]
    checks("the log says who did it", until(lambda: {"user.add", "user.lock", "user.remove", "access.add"} <= {e["action"] for e in log() if e["who"] == "remote.boss"}), log())
    everything = ""
    for folder, _, names in os.walk(daemon.data):
        for name in names:
            path = os.path.join(folder, name)
            if os.path.isfile(path) and not os.path.islink(path):
                everything += open(path, errors="replace").read()
    checks("no password is written anywhere", SECRET not in everything + daemon.log() and "another one" not in everything + daemon.log())

    # Sin el demonio delante, y al apagarlo.
    h = Helper(daemon)
    checks("helper: a key without the permission", not h.ask(weak, "access-user-add", s(), "eve", "", SECRET)[0])
    checks("helper: it works", h.ask(boss, "access-user-add", s(), "eve", "", SECRET)[0] and line("passwd", "eve") is not None)
    checks("turning admin off turns this off too", daemon.run("access", "admin", "off", "--yes")[0] == 0 and daemon.run("access", "admin", "on", "--yes")[0] == 0
           and not h.ask(boss, "access-user-remove", s(), "eve")[0] and line("passwd", "eve") is not None)
    h.close()


if __name__ == "__main__":
    main("users", run)
