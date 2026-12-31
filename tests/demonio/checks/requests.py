"""Emparejar porque lo pide otro equipo (kintsugictl remote offer, pair-offer, pairing y pair-request): el código
sale en un módulo, nunca en la respuesta; da un token de los que se dejaron hechos, y cada uno vale una vez.

uso: requests.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import json, os, re, socket, stat
from access import enter, token
from harness import main, until
from pairing import as_gateway, logs, pair, refused, send, start

WALL = """!# module
!# export pair_show, shown, who, refuse, caller
!# permission state.read "*"
!# import "daemon"
var shown = null, who = null, no = null;
function refuse(why) { no = why; return true; }
function caller() { return daemon.caller(); }
function pair_show(p) {
    if (daemon.caller()?.kind != "script" || daemon.caller().name != "daemon") { return false; }
    shown = p;
    if (p != null) { who = [daemon.allowed("state.read", "home.a"), daemon.allowed("state.read", "work.a")]; }
    return no ?? true;
}
"""
PLAIN = "!# module\n!# export a\nvar a = 1;\n"
ALLOW = ("--allow", "state.read home.*", "--allow", "modules.use wall")


def run(daemon, checks, options):
    daemon.kintsugid = options[0]
    start(daemon)
    for name, text in (("wall", WALL), ("plain", PLAIN)):
        daemon.write(name + ".pz", text)
        code, out = daemon.run("daemon", "install", name + ".pz", "--yes")
        checks("install " + name, code == 0, out)

    eyes = token(daemon, "eyes", "--allow", "modules.use wall")

    def of(order):
        c, _ = enter(daemon, eyes)
        r = c.ask(order)
        c.close()
        return r["value"] if r["ok"] else r
    shown = lambda: of("module_get wall shown")
    pairing = lambda: json.loads(send(daemon, "pairing")[0])
    request = lambda name="laptop", host="192.0.2.1": json.loads(send(daemon, "pair-request", name, host)[0])
    offered = lambda: json.loads(daemon.run("remote", "offer", "--json")[1])["names"]

    # Mientras nadie lo encienda, no.
    host = re.sub("[^a-z0-9_-]", "-", socket.gethostname().split(".")[0].lower())
    checks("nothing to say in the network", pairing() == {"version": 1, "ok": True, "open": False, "requests": False, "name": host}, pairing())
    code, out = daemon.run("access", "name")
    checks("it is called like its host", code == 0 and out.strip().startswith(host + "  "), out)
    for bad in ("Living Room", "-a", "x" * 65, "ñ", "a.b"):
        code, out = daemon.run("access", "name", bad, "--yes")
        checks("a name that is not valid: " + bad, code == 1 and pairing()["name"] == host, out)
    code, out = daemon.run("access", "name", "living-room", "--yes")
    checks("another name, at once", code == 0 and pairing()["name"] == "living-room" and daemon.run("access", "name")[1].strip() == "living-room", out)
    r = request()
    checks("nor to show", r["code"] == "requests" and "does not accept requests" in r["error"] and shown() is None, [r, shown()])
    for args, why in ((("plain", *ALLOW), "can show a code"), (("nobody", *ALLOW), "can show a code"), (("wall",), "at least one permission"),
                      (("wall", *ALLOW, "--count", "17"), "from 1 to 16"), (("--off", "--what"), "unknown option")):
        code, out = daemon.run("remote", "offer", *args, "--yes")
        checks("remote offer " + " ".join(args) + ": no", code == 1 and why in out and offered() == [], out)

    code, out = daemon.run("remote", "offer", "wall", *ALLOW, "--count", "3", "--yes")
    checks("remote offer", code == 0 and offered() == ["wall-1", "wall-2", "wall-3"], out)
    checks("no token is printed", not re.search(r"[A-Za-z0-9+/=]{100,}", out), out)
    path = os.path.join(daemon.data, "state", "pair_requests.json")
    checks("what is kept is only for the daemon", stat.S_IMODE(os.stat(path).st_mode) == 0o600)
    checks("now it is seen in the network", pairing()["requests"] and not pairing()["open"])
    with daemon.connect() as c:
        r = c.ask("pair-request laptop 192.0.2.1")
        checks("only the gateway can ask", r["code"] == "denied", r)
    with daemon.connect() as c:
        checks("nor see if there is something", c.ask("pairing")["code"] == "denied")
    with as_gateway(), daemon.connect() as c:
        r = c.ask("pair-offer")
    checks("and the gateway offers nothing", r["code"] == "remote", r)

    # Se pide: el código sale allí y no en la respuesta.
    r = request()
    p = shown()
    checks("a request is shown", r == {"version": 1, "ok": True, "seconds": 120}, r)
    checks("with who asks, and by which address", p and p["name"] == "laptop" and p["host"] == "192.0.2.1" and p["seconds"] == 120 and p["computer"] == "living-room", p)
    checks("the module acts with what that token can do", of("module_get wall who") == [True, False], of("module_get wall who"))
    checks("it is open", pairing()["open"])
    checks("one at a time", request("other")["code"] == "busy" and shown() == p)
    line, closed, _ = pair(daemon, p["code"])
    r = json.loads(line)
    checks("who reads the code gets a token", r["ok"] and r["pair"] == "wall-1" and r["computer"] == "living-room" and closed, line)
    checks("it is not shown any more", until(lambda: shown() is None))
    checks("that token is not given again", offered() == ["wall-2", "wall-3"], offered())
    c, answer = enter(daemon, r["token"])
    checks("and it can do what was said", answer["ok"] and c.ask("read home.a")["ok"] and not c.ask("read work.a")["ok"], answer)
    r = c.ask('module_call wall pair_show [{"name":"x","code":"y"}]')
    c.send("module_call wall caller []")
    who = json.loads(c.line())["value"]
    checks("a module knows how it is called", who == {"name": "wall-1", "kind": "remote", "label": "laptop"}, who)
    checks("and who looks at the list", "wall-1 (laptop)" in daemon.run("access", "list")[1])
    checks("another computer cannot show codes", r["ok"] and r["value"] is False and shown() is None, r)
    c.close()

    for bad in (("a b", "1.1.1.1"), ("x" * 65,), ('"',), ("ñ",), ("",), ("laptop", "a/b"), ("laptop", '"'), ("laptop", "1.1.1.1", "more")):
        line, _ = send(daemon, "pair-request", *bad)
        checks(f"badly written: {bad}", json.loads(line)["code"] == "usage" and shown() is None, line)

    # Cinco fallos, o que el módulo no quiera.
    request()
    lost = shown()["code"]
    for _ in range(5):
        refused(daemon, "A" * 16)
    checks("five wrong tries take it away", until(lambda: shown() is None) and refused(daemon, lost))
    checks("but the token is still there for the next one", offered() == ["wall-2", "wall-3"])
    of('module_call wall refuse [{"error":"the screen is off"}]')
    r = request()
    lost = "" if shown() is None else shown()["code"]
    checks("the module can say no", r["code"] == "requests" and r["error"] == "the screen is off" and until(lambda: shown() is None), r)
    of("module_call wall refuse [false]")
    checks("also without a reason", request()["error"] == "that computer could not show the code")
    checks("and no code stays open", not pairing()["open"])
    of("module_call wall refuse [null]")

    # Sigue al reiniciar; completar; quitar uno; apagar.
    daemon.stop()
    start(daemon)
    checks("its name too", json.loads(daemon.run("access", "list", "--json")[1])["people"][-1].get("label") == "laptop" or "(laptop)" in daemon.run("access", "list")[1])
    code, out = daemon.run("access", "name", "--auto", "--yes")
    checks("the name of the host again", code == 0 and pairing()["name"] == host, out)
    checks("it goes on after a restart", offered() == ["wall-2", "wall-3"] and request()["ok"])
    checks("and the code is good", json.loads(pair(daemon, shown()["code"])[0])["pair"] == "wall-2")
    code, out = daemon.run("remote", "offer", "wall", *ALLOW, "--count", "3", "--yes")
    checks("again: only the ones that are missing", code == 0 and offered() == ["wall-3", "wall-4", "wall-5"], f"{out} {offered()}")
    daemon.run("remote", "remove", "wall-4", "--yes")
    checks("one that is removed is not offered", offered() == ["wall-3", "wall-5"], offered())
    checks("one more is shown", request()["ok"] and shown() is not None)
    code, out = daemon.run("remote", "offer", "--off", "--yes")
    checks("turned off: the code goes at once", until(lambda: shown() is None) and not pairing()["open"])
    left = sorted(f for f in os.listdir(os.path.join(daemon.data, "remote")) if f.startswith("wall-"))
    checks("off", code == 0 and offered() == [] and not pairing()["requests"] and request()["code"] == "requests", out)
    checks("the ones already paired go on", left == ["wall-1.json", "wall-2.json"], left)
    log = logs(daemon)
    checks("the log says who asked", '"laptop" asks for access ("wall-1")' in log)
    checks("and no code", p["code"] not in log)
    daemon.stop()


if __name__ == "__main__":
    main("requests", run)
