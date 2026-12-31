"""Qué puede cada equipo que entra por la pasarela (access.json): su lista, sus
grupos y su interruptor, que valen al momento en una conexión abierta; un módulo
no presta lo que puede a quien no lo tiene; y audit.log.

uso: access.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import json, os, resource, subprocess, time
from harness import main, until
from pairing import as_gateway, start


def token(daemon, name, *options):
    code, out = daemon.run("remote", "add", name, *options, "--yes")
    found = [l for l in out.splitlines() if len(l) > 100 and " " not in l]
    if code or not found:
        raise RuntimeError(f"remote add {name}: {code}\n{out}")
    return found[0]


def enter(daemon, tok):
    """Una conexión de la pasarela con ese token, y lo que contestó el demonio."""
    with as_gateway():   # el demonio mira quién es al aceptar la conexión
        c = daemon.connect()
        return c, c.ask("remote " + tok)


BOSS = """!# module
!# export stop, seen, who, may, own
!# permission scripts.view
!# permission scripts.control "*"
!# permission state.read "*"
!# import "daemon"
var own = 1;
function stop(name) { return daemon.stop(name); }
function seen() { return daemon.scripts().length; }
function who() { return daemon.caller(); }
function may(permission, target) { return daemon.allowed(permission, target); }
"""
MIDDLE = """!# module
!# export stop, who
!# permission modules.use "boss"
!# permission scripts.control "*"
!# import "daemon"
!# connect "boss" in boss
function stop(name) { return boss.stop(name); }
function who() { return boss.who(); }
"""


LAZY = """!# module
!# export slow, stop, stop_and_go_on
!# permission scripts.control "*"
!# import "daemon"
function slow() { var i = 0; while (true) { i += 1; } }
function stop(name) { return daemon.stop(name); }
function stop_and_go_on(name) { daemon.stop(name); slow(); }
"""
CALLER = """!# module
!# export go
!# permission modules.use "lazy"
!# permission scripts.control "*"
!# import "daemon"
!# connect "lazy" in lazy
function go() { return lazy.stop_and_go_on("caller"); }
"""


def quitting(daemon, checks):
    """Lo que estaba a medias cuando a alguien le quitan el acceso."""
    access = lambda *a: daemon.run("access", *a, "--yes")
    daemon.write("lazy.pz", LAZY)
    daemon.write("caller.pz", CALLER)
    daemon.install("lazy", "caller")
    until(lambda: daemon.state_of("lazy") == daemon.state_of("caller") == "serving")
    with daemon.connect() as c:
        c.ask("request scripts.control ticker")
        c.ask("start ticker")
    until(lambda: daemon.state_of("ticker") in ("running", "waiting"))
    tok = token(daemon, "leaver", "--allow", "modules.use *", "--allow", "scripts.control *")

    busy, _ = enter(daemon, tok)
    queued, _ = enter(daemon, tok)
    busy.send("module_call lazy slow []")
    queued.send('module_call lazy stop ["ticker"]')
    access("disable", "leaver")
    checks("what is waiting in a module is told no", json.loads(queued.line())["code"] == "disabled")
    with daemon.connect() as c:   # detrás de las dos: cuando contesta, ya pasó su turno
        c.ask("request modules.use lazy")
        c.ask('module_call lazy stop ["nobody"]')
    checks("and it is not done later", daemon.state_of("ticker") in ("running", "waiting"), daemon.state_of("ticker"))
    access("enable", "leaver")

    c, _ = enter(daemon, tok)
    c.send("module_call caller go []")
    time.sleep(0.3)
    began = time.monotonic()
    with daemon.connect() as d:
        d.ask("hello")
    took = time.monotonic() - began
    checks("stopping who waits for a module does not stop the daemon", took < 2 and until(lambda: daemon.state_of("caller") == "stopped"), took)

    # Una espera: el valor de después de quitarle el permiso no llega nunca.
    tok = token(daemon, "waiter", "--allow", "state.read home.*")
    got = []
    for i in range(3):
        c, _ = enter(daemon, tok)
        c.send(f"wait home.w {c.ask('read home.w')['key_version']} 60")
        with daemon.connect() as d:
            d.ask("request state.write home.*")
            access("revoke", "waiter", "state.read home.*")
            d.ask(f'write home.w "secret-{i}"')
        got.append(c.line())
        access("allow", "waiter", "state.read home.*")
    checks("a wait gives nothing written after losing the permission", all('"no_permission"' in g for g in got), got)

    # Quitar a alguien con access.json roto y acabar después.
    path = os.path.join(daemon.data, "access.json")
    installer = lambda *a: subprocess.run([daemon.env["KINTSUGI_INSTALLER"], "--data", daemon.data, *a], capture_output=True,
                                          text=True, env=daemon.env)
    good = open(path).read()
    with open(path, "w") as f:
        f.write("{")
    r = installer("remote-remove", "leaver")
    checks("remove says that it could not finish", r.returncode == 1 and "run it again" in r.stderr, r.stderr)
    with open(path, "w") as f:
        f.write(good)
    checks("a new computer does not get what was left", installer("remote-add", "leaver", "60").returncode == 1)
    checks("removing again finishes", installer("remote-remove", "leaver").returncode == 0
           and "leaver" not in json.load(open(path))["people"] and installer("remote-remove", "leaver").returncode == 1)

    # Un fallo pasajero al leer access.json no deja fuera a nadie para siempre.
    c, _ = enter(daemon, tok)
    c.ask("read home.a")
    pid = daemon.process.pid
    before = resource.prlimit(pid, resource.RLIMIT_NOFILE)
    used = None   # los que siguen abiertos: en un solo vistazo sale también el archivo que esté leyendo
    for _ in range(20):
        seen = {int(n) for n in os.listdir(f"/proc/{pid}/fd")}
        used = seen if used is None else used & seen
        time.sleep(0.05)
    free = next(n for n in range(4096) if n not in used)   # menos no: poll() fallaría con las que ya hay
    resource.prlimit(pid, resource.RLIMIT_NOFILE, (free, before[1]))
    access("allow", "waiter", "state.read other.*")
    checks("without descriptors it is closed", json.loads(c.line())["code"] == "access")
    resource.prlimit(pid, resource.RLIMIT_NOFILE, before)
    checks("and open again by itself", until(lambda: enter(daemon, tok)[1]["ok"], 15))


def insisting(daemon, checks):
    """Nombres enormes y dos que insisten a la vez."""
    audit = os.path.join(daemon.data, "audit.log")
    with daemon.connect() as c:
        size = os.path.getsize(audit)
        answers = [c.ask(f"{o} " + "A" * 200000)["code"] for o in ("stop", "start", "reload", "logs", "follow")]
    checks("a name that cannot be is refused before asking or writing", answers == ["usage"] * 5 and os.path.getsize(audit) == size, answers)
    noisy, _ = enter(daemon, token(daemon, "noisy", "--allow", "state.read x"))
    other, _ = enter(daemon, token(daemon, "other", "--allow", "state.read x"))
    for i in range(45):
        noisy.ask(f"read z{i}")
    other.ask("write secret 1")
    wrote = [json.loads(l) for l in open(audit)]
    checks("one that insists does not hide the others", any(e["who"] == "remote.other" and e["target"] == "secret" for e in wrote))


def run(daemon, checks, options):
    daemon.kintsugid = options[0]
    start(daemon)
    daemon.write("boss.pz", BOSS)
    daemon.write("middle.pz", MIDDLE)
    daemon.install("boss", "middle", "ticker")
    until(lambda: daemon.state_of("boss") == daemon.state_of("middle") == "serving")
    path = os.path.join(daemon.data, "access.json")
    audit = os.path.join(daemon.data, "audit.log")
    access = lambda *a: daemon.run("access", *a, "--yes")
    call = lambda c, module, f, *a: c.ask(f"module_call {module} {f} {json.dumps(a)}")
    entries = lambda: [json.loads(l) for l in open(audit)] if os.path.exists(audit) else []
    wrote = lambda **k: until(lambda: any(all(e[x] == v for x, v in k.items()) for e in entries()), 10)

    # --- se apunta aunque aún no haya entrado nadie
    access("group", "early", "--allow", "scripts.view")
    checks("a change is written before anyone connects", os.path.exists(path) and until(
        lambda: os.path.exists(audit) and wrote(action="group.permissions", target="early", done=True), 10))
    access("group", "early", "--remove")

    # --- la lista de cada uno
    tok = token(daemon, "laptop", "--allow", "modules.use *")
    with open(os.path.join(daemon.data, "remote", "laptop.json")) as f:
        checks("the token only says who it is", json.load(f)["permissions"] == [])
    laptop, r = enter(daemon, tok)
    checks("it enters with its list", r["ok"] and r["permissions"] == [{"permission": "modules.use", "scope": "*"}], r)
    r = call(laptop, "boss", "who")
    checks("the module knows who calls", r.get("value") == {"name": "laptop", "kind": "remote"}, r)
    r = call(laptop, "middle", "who")
    checks("and through another module, who began", r.get("value") == {"name": "laptop", "kind": "remote"}, r)
    r = call(laptop, "boss", "stop", "ticker")
    checks("a module that can do everything is of no use to who cannot", not r["ok"]
           and 'laptop has no permission to stop "ticker" (it needs scripts.control "ticker")' in r["error"]
           and daemon.state_of("ticker") != "stopped", r)
    checks("neither through another one", not call(laptop, "middle", "stop", "ticker")["ok"]
           and not call(laptop, "boss", "seen")["ok"] and daemon.state_of("ticker") != "stopped")
    checks("the denial is written", wrote(who="remote.laptop", through="boss", action="scripts.control", target="ticker", done=False))
    checks("allowed", call(laptop, "boss", "may", "scripts.control", "ticker")["value"] is False
           and call(laptop, "boss", "may", "modules.use", "boss")["value"] is False   # no lo tiene el módulo
           and "error" in call(laptop, "boss", "may", "fly", "x"))

    # --- cambia y la conexión abierta lo nota
    # --- admin: todo lo que se puede desde otro equipo, y nada para un script
    checks("admin", access("allow", "laptop", "admin")[0] == 0 and call(laptop, "boss", "seen").get("value") == 3
           and call(laptop, "boss", "may", "scripts.control", "ticker")["value"] is True
           and call(laptop, "boss", "may", "shares.write", "/srv")["value"] is False   # el módulo no lo tiene
           and call(laptop, "boss", "may", "memory.read", "ticker")["value"] is False)
    checks("admin reaches the global state", laptop.ask("write made.by_admin 1")["ok"] and laptop.ask("read made.by_admin")["ok"]
           and laptop.ask("delete made.by_admin")["ok"])
    checks("but not the orders of this computer", all(laptop.ask(o)["code"] == "remote" for o in
           ("status", "stop ticker", "shutdown", "memory", "request state.read *", "system")))
    checks("taking admin away", access("revoke", "laptop", "admin")[0] == 0 and not call(laptop, "boss", "seen").get("value")
           and laptop.ask("read made.by_admin")["code"] == "no_permission")
    daemon.write("greedy.pz", '!# import "daemon"\n!# permission admin\nconsole.log("hi");\n')
    code, out = daemon.run("install", "greedy.pz", "--yes")
    checks("a script cannot have it", code != 0 and "admin is only for other computers" in out, out)
    code, out = access("allow", "laptop", "scripts.view", "scripts.control ticker")
    checks("allow", code == 0, out)
    checks("the open connection has it at once", call(laptop, "boss", "seen").get("value") == 3
           and call(laptop, "boss", "may", "scripts.control", "ticker")["value"] is True)
    checks("only for what it says", not call(laptop, "boss", "stop", "middle")["ok"] and daemon.state_of("middle") == "serving")
    checks("now it stops it", call(laptop, "boss", "stop", "ticker").get("value") is True
           and until(lambda: daemon.state_of("ticker") == "stopped"))
    checks("and it is written", wrote(who="remote.laptop", through="boss", action="stop", target="ticker", done=True)
           and wrote(action="access.permissions", target="laptop", done=True))
    code, out = access("revoke", "laptop", "scripts.control ticker")
    checks("revoke", code == 0 and call(laptop, "boss", "may", "scripts.control", "ticker")["value"] is False, out)
    code, out = access("revoke", "laptop", "state.read x")
    checks("revoke what it does not have", code == 1 and "is not in the list" in out, out)

    # --- grupos
    code, out = access("group", "support", "--allow", "scripts.control *", "--allow", "state.read home.*")
    checks("a group", code == 0, out)
    checks("a group gives nothing to who is not in it", laptop.ask("read home.a")["code"] == "no_permission")
    code, out = access("join", "laptop", "support")
    checks("join", code == 0 and laptop.ask("read home.a")["ok"]
           and call(laptop, "boss", "may", "scripts.control", "middle")["value"] is True, out)
    out = daemon.run("access", "list", "--json")[1]
    listed = json.loads(out)
    checks("list", listed["people"][0]["groups"] == ["support"] and listed["people"][0]["connected"]
           and len(listed["people"][0]["own"]) == 2 and len(listed["people"][0]["permissions"]) == 4, out)
    out = daemon.run("access", "list")[1]
    checks("list for people", "laptop  connected  in support" in out and "group support" in out, out)
    laptop.send(f"wait home.a {laptop.ask('read home.a')['key_version']} 60")
    access("group", "support", "--allow", "scripts.view")
    checks("a wait ends when it loses the permission", json.loads(laptop.line()).get("code") == "no_permission")
    checks("changing the group changes who is in it", laptop.ask("read home.a")["code"] == "no_permission")
    access("group", "support", "--allow", "state.read home.*")
    checks("leave", access("leave", "laptop", "support")[0] == 0 and laptop.ask("read home.a")["code"] == "no_permission")
    access("join", "laptop", "support")
    checks("remove the group", access("group", "support", "--remove")[0] == 0 and laptop.ask("read home.a")["code"] == "no_permission"
           and json.load(open(path))["people"]["laptop"]["groups"] == [])
    checks("a group that is not there", access("join", "laptop", "nobody")[0] == 1 and access("group", "x", "--allow", "memory.read *")[0] == 1)

    code, out = daemon.run("remote", "add", "other", "--group", "nobody", "--yes")
    checks("a token for a group that is not there", code == 1 and 'no group called "nobody"' in out and "Sanitizer" not in out
           and not os.path.exists(os.path.join(daemon.data, "remote", "other.json")), out)
    code, out = access("group", "many", *[a for i in range(65) for a in ("--allow", f"state.read k{i}")])
    checks("too many permissions", code == 1 and "too many permissions" in out and "Sanitizer" not in out, out)

    # --- apagar
    second, _ = enter(daemon, tok)
    code, out = access("disable", "laptop")
    checks("disable closes a connection that is quiet", code == 0 and json.loads(second.line())["code"] == "disabled" and second.line() is None, out)
    checks("and no other gets in", enter(daemon, tok)[1]["code"] == "disabled")
    access("enable", "laptop")
    laptop, r = enter(daemon, tok)
    checks("enable: the same token works again", r["ok"], r)

    # --- otro token para el mismo
    new = token(daemon, "laptop")
    r = enter(daemon, new)[1]
    checks("another token keeps what it could do", {p["permission"] for p in r["permissions"]} == {"modules.use", "scripts.view"}, r)
    checks("and the old one is worth nothing", enter(daemon, tok)[1]["code"] == "revoked")
    checks("remove", daemon.run("remote", "remove", "laptop", "--yes")[0] == 0 and json.load(open(path))["people"] == {}
           and enter(daemon, new)[1]["code"] == "revoked")

    # --- los de antes: permisos firmados y sin access.json
    old = token(daemon, "old", "--allow", "state.read home.*")
    serial = json.load(open(path))["serial"]
    checks("an old list does not undo a new one", daemon.run("access", "allow", "old", "state.read x", "--yes")[0] == 0)
    r = subprocess.run([daemon.env["KINTSUGI_INSTALLER"], "--data", daemon.data, "access-permissions", str(serial), "old"],
                       capture_output=True, text=True, env=daemon.env)
    checks("the installer refuses a list seen before", r.returncode == 1 and "changed meanwhile" in r.stderr, r.stderr)

    # --- access.json roto: no entra nadie
    good = open(path).read()
    c, _ = enter(daemon, old)
    for what, text in (("is cut", good[:40]), ("is empty", ""), ("has another version", good.replace('"version":1', '"version":2')),
                       ("names a group that is not there", good.replace('"groups":[]', '"groups":["ghost"]')),
                       ("gives the memory", good.replace('"state.read"', '"memory.read"')),
                       ("has no switch", good.replace('"enabled":true,', ''))):
        with open(path + ".new", "w") as f:
            f.write(text)
        os.rename(path + ".new", path)
        checks("nobody gets in if access.json " + what, enter(daemon, old)[1]["code"] == "access")
    checks("nor stays", json.loads(c.line())["code"] == "access")   # se lo dice sin que pregunte
    with open(path + ".new", "w") as f:
        f.write(good)
    os.rename(path + ".new", path)
    checks("and back when it is fixed", enter(daemon, old)[1]["ok"])

    # --- lo que cambia con el demonio parado también se apunta, una vez
    daemon.stop()
    access("group", "offline", "--allow", "scripts.view")
    start(daemon)
    daemon.stop()
    start(daemon)
    checks("a change made while the daemon is stopped is written once",
           [e["target"] for e in entries() if e["target"] == "offline"] == ["offline"])
    checks("no change is missing or repeated", sum(e["action"].startswith(("access.", "group.")) for e in entries())
           == json.load(open(path))["serial"])

    insisting(daemon, checks)
    quitting(daemon, checks)

    # --- un equipo no ocupa el sitio de los demás, ni pide más por abrir más conexiones
    tok, other = token(daemon, "greedy", "--allow", "state.read home.*"), token(daemon, "modest", "--allow", "state.read home.*")
    many = [enter(daemon, tok) for _ in range(16)]
    checks("16 connections of a computer", all(r["ok"] for _, r in many), many[-1][1])
    c, r = enter(daemon, tok)
    checks("one more is refused", r["code"] == "limit" and "at most 16" in r["error"], r)
    checks("and another computer gets in", enter(daemon, other)[1]["ok"])
    codes = []
    for _ in range(3):   # más que dos segundos enteros
        for c, _r in many:
            c.sock.sendall(b"hello\n" * 20)
        codes += [json.loads(c.line()).get("code") for c, _r in many for _i in range(20)]
    checks("100 orders per second between all of them", "limit" in codes, len(codes))
    for c, _r in many:
        c.close()
    checks("they leave their place", until(lambda: enter(daemon, tok)[1]["ok"]))

    # --- quien insiste no llena el registro
    c, _ = enter(daemon, old)
    before = len(entries())
    for i in range(90):
        c.ask(f"read other.{i}")
    checks("many denials do not fill the log", len(entries()) - before <= 61, len(entries()) - before)
    code, out = daemon.run("access", "log", "-n", "5", "--json")
    checks("access log", code == 0 and len(json.loads(out)) == 5, out)
    checks("no token is in the log", not any(t[:60] in open(audit).read() for t in (tok, new, old)))

    # --- este mismo equipo
    daemon.write("outside.pz", '!# import "daemon"\n!# permission modules.use "boss"\n!# connect "boss" in boss\n'
                 'console.log(to_json(boss.who()), boss.stop("middle"), daemon.caller() == null);\n')
    code, out = daemon.run("outside.pz")
    checks("a script of this computer is a user", f'"kind":"user"' in out and "true" in out.splitlines()[-1]
           and daemon.state_of("middle") == "serving", out)


if __name__ == "__main__":
    main("access", run)
