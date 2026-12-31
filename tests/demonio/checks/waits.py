"""Las esperas que dependen del demonio (daemon.wait y las llamadas a módulos):
llega el cambio, se vence el plazo, y el demonio se para o se cae mientras.

uso: waits.py kintsugictl kintsugid kintsugi-installer
"""
import os, re, socket, threading, time
from harness import SCRIPTS, Connection, main, until

CLIENT = os.path.join(SCRIPTS, "client.pz")


class Tap:
    """Un socket en medio de kintsugictl y el demonio: dice cuándo pasa una
    orden (así no hay que esperar «un rato» a que llegue) y puede callarse."""

    def __init__(self, daemon, name, mute=None):
        self.daemon, self.mute = daemon, mute
        self.path = os.path.join(daemon.work, name)
        self.seen, self.news = [], threading.Condition()
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(self.path)
        self.server.listen()
        threading.Thread(target=self._listen, daemon=True).start()

    def _listen(self):
        while True:
            try:
                s, _ = self.server.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(s,), daemon=True).start()

    def _serve(self, s):
        client = Connection("", s)
        try:
            with client, self.daemon.connect() as d:
                while (order := client.line()) is not None:
                    d.send(order)
                    with self.news:
                        self.seen.append(order)
                        self.news.notify_all()
                    if self.mute and order.startswith(self.mute):
                        client.line()   # sin respuesta, hasta que el cliente se canse
                        return
                    line = d.line()
                    if line is None:
                        return
                    client.send(line)
        except OSError:
            pass

    def client(self, *ops):
        self.seen.clear()
        return self.daemon.popen(CLIENT, "--", *ops, env={"KINTSUGI_SOCKET": self.path})

    def wait_for(self, start, process):
        with self.news:
            if self.news.wait_for(lambda: any(o.startswith(start) for o in self.seen), 60):
                return process
        process.kill()
        raise RuntimeError(f"{start} did not reach the daemon:\n{process.communicate()[0]}")


def finish(process):
    out = re.sub(r"\x1b\[[0-9;]*m", "", process.communicate(timeout=60)[0])
    return process.returncode, out


def writer(daemon):
    c = daemon.connect()
    c.ask("request state.read home.* state.write home.* state.delete home.*")
    return c


def client(daemon, checks, tap, muted):
    lost = muted.client("wait:home.a|0", "read:home.a")   # tarda sus 5 s mientras van las demás
    with writer(daemon) as w:
        p = tap.wait_for("wait ", tap.client("wait:home.a|200"))
        w.ask('write home.b "another key"')
        w.ask('write home.a "arrived"')
        code, out = finish(p)
        checks("the change arrives", code == 0 and 'wait => "arrived"' in out, out)

        start = time.monotonic()
        code, out = finish(tap.client("wait:home.a|1", "read:home.a"))
        checks("nothing changes: null at its time limit", code == 0 and "wait => null" in out and 'read => "arrived"' in out
               and time.monotonic() - start >= 1 and "ERROR" not in out, out)

        p = tap.wait_for("wait ", tap.client("wait:home.a|200", "read:home.a"))
        w.ask("delete home.a")
        code, out = finish(p)
        checks("the key is deleted: null, before the time limit", code == 0 and "wait => null" in out and "read => null" in out
               and "ERROR" not in out, out)
    code, out = finish(tap.client("wait:other.a|200", "read:home.a"))
    checks("a key without permission does not wait", 'daemon.wait: this program has no permission to read "other.a"' in out
           and "wait => null" in out, out)
    code, out = finish(lost)
    checks("the daemon does not answer: the script goes on", code == 0 and "daemon.wait: the daemon did not answer in time" in out
           and "wait => null" in out and "read => null" in out, out)


def falls(daemon, checks, tap):
    """El demonio desaparece mientras el programa espera algo de él."""
    for how, end in ("dies", daemon.kill), ("stops", daemon.stop):
        for order, ops in ("wait ", ["wait:home.a|200"]), ("module_call store spin", ["spin"]):
            p = tap.wait_for(order, tap.client(*ops, "read:home.a", "get", "connected"))
            if ops == ["spin"]:
                with daemon.connect() as c:
                    until(lambda: "spinning" in str(c.ask("logs store")))
            start = time.monotonic()
            end()
            took = time.monotonic() - start
            code, out = finish(p)
            what = ops[0].split(":")[0]
            checks(f"the daemon {how} during {what}: null, and the script goes on",
                   code == 0 and f"{what} => null" in out and "read => null" in out and "get => null" in out
                   and "connected => false" in out, f"exit {code}\n{out}")
            reason = {"wait": "daemon.wait: the daemon closed the connection"}.get(what)
            if how == "dies" and what == "spin":
                reason = "the daemon closed the connection"
            if reason:
                checks("  and it says why", reason in out, out)
            if how == "stops":
                checks("  and the daemon did not wait for it", took < 20, f"{took:.1f} s")
            daemon.start()
            until(lambda: daemon.state_of("store") == "serving")


def installed(daemon, checks):
    """Dentro del demonio: daemon.wait no ocupa un hilo ni impide pararlo."""
    def log():
        with daemon.connect() as c:
            return [l for l in c.ask("logs waiter 200")["lines"] if not l.startswith("[")]

    def said(start, n=1):
        return until(lambda: [l for l in log() if l.startswith(start)][n - 1:])

    def waiting():
        return until(lambda: daemon.state_of("waiter") == "waiting")

    daemon.install("waiter")
    with writer(daemon) as w:
        said("waiter: ready")
        checks("a script that waits is waiting", waiting(), daemon.state_of("waiter"))
        w.ask('write home.s {"n":1}')
        checks("the change arrives to a script", said("arrived:") == ['arrived: {"n":1}'], str(log()))
        checks("nothing changes: null", said("nothing:") == ["nothing: null"], str(log()))
        checks("0 seconds: null", said("instant:") == ["instant: null"], str(log()))
        checks("without permission: null", said("denied:") == ["denied: null"], str(log()))
        waiting()
        w.ask("delete home.s")
        checks("the key is deleted: null", said("deleted:") == ["deleted: null"], str(log()))
        waiting()
        checks("a script that waits can be stopped", w.ask("stop waiter") and
               until(lambda: daemon.state_of("waiter") == "stopped"), daemon.state_of("waiter"))
        w.ask("start waiter")
        said("waiter: ready", 2)
        waiting()
    daemon.kill()
    daemon.start()
    said("waiter: ready")
    waiting()
    with writer(daemon) as w:
        w.ask("write home.s 2")
    checks("after a crash the script starts again and its wait works", said("arrived:") == ["arrived: 2"], str(log()))
    daemon.run("daemon", "reload", "waiter")
    said("waiter: ready", 2)
    waiting()
    start = time.monotonic()
    checks("the daemon stops with a script that waits", daemon.stop() == 0 and time.monotonic() - start < 20)


def run(daemon, checks, _):
    daemon.start()
    daemon.install("store")
    until(lambda: daemon.state_of("store") == "serving")
    client(daemon, checks, tap := Tap(daemon, "tap.sock"), Tap(daemon, "mute.sock", "wait "))
    falls(daemon, checks, tap)
    installed(daemon, checks)


if __name__ == "__main__":
    main("waits", run)
