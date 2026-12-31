"""Cómo está el equipo (daemon.system, la orden `system`): hacen falta system.view en el módulo y en
quien lo llama, y no se cambia nada. Los servicios de systemd, con uno de mentira en un bus propio.

uso: system.py kintsugictl kintsugid kintsugi-installer test_system
"""
import json, os, shutil, subprocess, sys
from access import enter, token
from harness import main, until
from pairing import start

SEE = """!# module
!# export see
!# permission system.view
!# import "daemon"
function see(what) { return daemon.system(what); }
"""
WEAK = SEE.replace("!# permission system.view\n", "")
FAKE = """
import sys
from gi.repository import Gio, GLib
bus = Gio.DBusConnection.new_for_address_sync(sys.argv[1], Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT
    | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
unit = lambda name, load, active: (name, "The \\u00f1 of " + name, load, active, "sub", "", "/x", 0, "", "/")
UNITS = [unit("ssh.service", "loaded", "active"), unit("bad.service", "loaded", "failed"), unit("off.service", "loaded", "inactive"),
         unit("gone.service", "not-found", "inactive"), unit("home.mount", "loaded", "active")] + \\
        [unit("many%d.service" % i, "loaded", "active") for i in range(int(sys.argv[2]))]
xml = '<node><interface name="org.freedesktop.systemd1.Manager"><method name="ListUnits"><arg type="a(ssssssouso)" direction="out"/></method></interface></node>'
def call(c, sender, path, interface, method, args, invocation):
    invocation.return_value(GLib.Variant("(a(ssssssouso))", (UNITS,)))
bus.register_object("/org/freedesktop/systemd1", Gio.DBusNodeInfo.new_for_xml(xml).interfaces[0], call)
Gio.bus_own_name_on_connection(bus, "org.freedesktop.systemd1", 0, lambda *_: print("ready", flush=True), None)
GLib.MainLoop().run()
"""


def systemd(checks, test_system):
    try:
        import gi  # noqa: F401
    except ImportError:
        gi = None
    if not gi or not shutil.which("dbus-daemon"):
        print("  skip systemd: needs dbus-daemon and python gi")
        return
    bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address"], stdout=subprocess.PIPE, text=True)
    try:
        address = bus.stdout.readline().strip()
        env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address)
        ask = lambda: subprocess.run([test_system, "systemd"], env=env, capture_output=True, text=True)
        r = ask()
        checks("without systemd it says so", r.returncode == 1 and "systemd did not answer" in r.stdout, r)
        for many in (0, 500):
            fake = subprocess.Popen([sys.executable, "-c", FAKE, address, str(many)], stdout=subprocess.PIPE, text=True)
            try:
                fake.stdout.readline()
                r = ask()
                items = json.loads("[" + r.stdout + "]")
                if many:
                    checks("many services fit in a message", 100 < len(items) <= 300 and len(r.stdout) < 60000, len(items))
                else:
                    checks("the services of systemd", [(i["name"], i["state"]) for i in items] ==
                           [("ssh", "running"), ("bad", "failed"), ("off", "stopped")], r)
            finally:
                fake.kill()
                fake.wait()
    finally:
        bus.kill()
        bus.wait()


def run(daemon, checks, options):
    daemon.kintsugid = options[0]
    systemd(checks, options[1])
    daemon.write("see.pz", SEE)
    daemon.write("weak.pz", WEAK)
    start(daemon)
    daemon.install("see", "weak")
    until(lambda: daemon.state_of("see") == daemon.state_of("weak") == "serving")
    laptop, _ = enter(daemon, token(daemon, "laptop", "--allow", "modules.use *"))
    ask = lambda what, module="see": laptop.ask(f'module_call {module} see ["{what}"]')

    checks("without system.view it sees nothing", ask("summary").get("value") is None, ask("summary"))
    log = daemon.run("logs", "see")[1]
    checks("and it says what is missing", "laptop has no permission to see how this computer is (it needs system.view)" in log, log)
    checks("give it", daemon.run("access", "allow", "laptop", "system.view", "--yes")[0] == 0)
    checks("the module needs it too", ask("summary", "weak").get("value") is None)

    s = ask("summary")["value"]
    checks("summary", s["hostname"] == os.uname().nodename and s["kernel"] == os.uname().release and
           s["cpus"] == os.cpu_count() and 0 < s["memory"]["available"] < s["memory"]["total"] and len(s["load"]) == 3, s)
    checks("each core", len(s["cores"]) == s["cpus"] and all(c["mhz"] is None or 100 < c["mhz"] < 10000 for c in s["cores"]), s["cores"][:2])
    checks("disks", all(0 <= d["free"] <= d["size"] and d["device"][0] != " " for d in s["disks"]), s["disks"])
    p = ask("processes")["value"]
    memory = [i["memory"] for i in p["items"]]
    checks("processes", p["total"] >= len(memory) > 1 and memory == sorted(memory, reverse=True) and
           set(p["items"][0]) == {"pid", "name", "user", "state", "threads", "memory", "cpu_s"}, p["items"][:2])
    v = ask("services")["value"]
    checks("services", v is None or {"manager", "partial", "items"} == set(v), v)
    checks("nothing else", ask("shadow").get("value") is None and ask("../x").get("value") is None)
    checks("taking it away works at once", daemon.run("access", "revoke", "laptop", "system.view", "--yes")[0] == 0
           and until(lambda: ask("summary").get("value") is None))

    # --- desde este equipo, por el socket
    with daemon.connect() as c:
        r = c.ask("system")
        checks("the order", r["ok"] and r["value"]["hostname"] == s["hostname"], r)
        checks("the order, processes", len(c.ask("system processes")["value"]["items"]) > 1)
    daemon.write("mine.pz", '!# permission system.view\n!# import "daemon"\nconsole.log("host " + daemon.system().hostname);\n')
    code, out = daemon.run(os.path.join(daemon.work, "mine.pz"))
    checks("a program that is not installed", "host " + s["hostname"] in out, out)


if __name__ == "__main__":
    main("system", run)
