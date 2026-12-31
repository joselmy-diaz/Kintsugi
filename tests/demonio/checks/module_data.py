"""Los datos exportados de un módulo (state/modules/NOMBRE.kbc) y el estado
global (state/global.json) tras una parada normal, una muerte brusca y con el
archivo dañado. Lo básico está en ../run.sh.

uso: module_data.py kintsugictl kintsugid kintsugi-installer
"""
import glob, json, os
from harness import main, until


class Module:
    """Las variables y funciones del módulo, por una conexión con permiso."""

    def __init__(self, daemon, name):
        self.daemon, self.name = daemon, name
        until(lambda: daemon.state_of(name) == "serving")
        self.c = daemon.connect()
        self.c.ask(f"request modules.use {name}")

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.c.close()

    def get(self, variable):
        """La respuesta tal cual: un número escrito de otra forma también cuenta."""
        self.c.send(f"module_get {self.name} {variable}")
        return self.c.line()

    def call(self, function, *args):
        return self.c.ask(f"module_call {self.name} {function} {json.dumps(args)}").get("value")

    def everything(self):
        exports = next(m for m in self.c.ask("modules")["modules"] if m["name"] == self.name)["exports"]
        return dict({v: self.get(v) for v in exports}, described=self.call("describe"))


def different(a, b):
    return "\n".join(f"{k}: {str(a[k])[:200]} -> {str(b.get(k))[:200]}" for k in a if a[k] != b.get(k))


def kinds(daemon, checks):
    daemon.start()
    daemon.install("kinds", "store")
    with Module(daemon, "kinds") as m:
        fresh = m.everything()
        m.call("fill")
        m.call("deepen", 40)
        filled = m.everything()
    values = {k: json.loads(v).get("value") for k, v in filled.items() if k != "described"}
    checks("every variable has its value", values["biggest"] == 2**63 - 1 and values["text"] == 'ñandú 😀 "quotes" \\ \n\t end'
           and values["object"] == {"a": 1, "with space": 2, "ñ": [3], "": 4} and len(values["many"]) == 2000
           and values["list"] == [1, "two", 3.5, True, [], {}, None]
           and values["untouched"] == {"from": "the code"} and values["nothing"] is None, str(values)[:1500])
    # Una función no se puede guardar: esa variable vuelve a lo que dice el código; las demás, no.
    filled["with_function"] = fresh["with_function"]
    for how, end in ("a normal stop", daemon.stop), ("a crash", daemon.kill), ("another crash, without changes", daemon.kill):
        end()
        daemon.start()
        with Module(daemon, "kinds") as m:
            now = m.everything()
            checks(f"every type survives {how}", now == filled, different(filled, now))
            if how == "a normal stop":
                # Lo último antes de morir ya está en el disco cuando contesta.
                m.call("deepen", 41)
                filled["deep"] = m.get("deep")
                checks("  (there is something new)", filled["deep"] != now["deep"])


def interrupted(daemon, checks):
    """Una escritura que no terminó no estropea la anterior ni impide la siguiente."""
    saved = os.path.join(daemon.data, "state", "modules", "store.kbc")
    with Module(daemon, "store") as m:
        m.call("set", "good")
    daemon.kill()
    with open(saved, "rb") as f:
        good = f.read()
    with open(saved + ".tmp", "wb") as f:
        f.write(good[:len(good) // 2])
    daemon.start()
    with Module(daemon, "store") as m:
        checks("a half-written copy is ignored", json.loads(m.get("value"))["value"] == "good", m.get("value"))
        m.call("set", "better")
    checks("and the next save works", not os.path.exists(saved + ".tmp"))
    daemon.kill()
    daemon.start()
    with Module(daemon, "store") as m:
        checks("  with its data", json.loads(m.get("value"))["value"] == "better", m.get("value"))
    return saved


def damaged(daemon, checks, saved):
    """Cortado, vacío o con otros bytes: el demonio arranca, el módulo empieza de
    nuevo y el archivo se guarda aparte."""
    with open(saved, "rb") as f:
        good = f.read()
    cases = {"empty": b"", "half a header": good[:6], "cut in the header": good[:20], "cut in the middle": good[:len(good) * 2 // 3],
             "without its last byte": good[:-1], "with an unknown instruction at the end": good + b"\xff"}
    # Lo que queda se lee bien, pero falta la otra variable: lo sabe por la cuenta.
    cases["cut between two variables"] = good[:good.index(b"\x05value") + 6]
    for what, bytes_ in cases.items():
        daemon.stop()
        for old in glob.glob(saved + ".corrupt-*"):
            os.remove(old)
        with open(saved, "wb") as f:
            f.write(bytes_)
        daemon.start()
        with Module(daemon, "store") as m:
            value = json.loads(m.get("value")).get("value")
            kept = glob.glob(saved + ".corrupt-*")
            same = len(kept) == 1 and open(kept[0], "rb").read() == bytes_
            checks(f"data {what}: it starts again and the file is kept", value == "new" and same, f"value {value}, kept {kept}")
            m.call("set", "after " + what)
        daemon.kill()
        daemon.start()
        with Module(daemon, "store") as m:
            checks("  and what comes later is saved", json.loads(m.get("value")).get("value") == "after " + what, m.get("value"))


def thrown(daemon, checks):
    daemon.install("thrower")
    with Module(daemon, "thrower") as m:
        before = m.call("count")
        answer = m.c.ask("module_call thrower refuse []")
        checks("a throw arrives as an error", answer["ok"] is False and "not today" in answer["error"], str(answer))
        checks("  and the calls after it work as before", before == 2 and m.call("count") == 2, f"before {before}, after {m.call('count')}")


def global_state(daemon, checks):
    values = {"home.null": "null", "home.true": "true", "home.big": "9007199254740991", "home.decimal": "0.1", "home.text": '"ñ 😀 \\" \\\\ \\n"',
              "home.empty": '""', "home.list": '[1,[2,[]],{}]', "home.object": '{"a b":{"c":null}}', "home.line": '"},\\n{"'}
    def ask():
        c = daemon.connect()
        c.ask("request state.read * state.write * state.delete *")
        return c

    def read(c):
        found = {}
        for k in values:
            c.send("read " + k)
            line = c.line()
            found[k] = line[line.index('"value":') + 8:line.index(',"key_version"')]
        return found
    with ask() as c:
        for k, v in values.items():
            c.ask(f"write {k} {v}")
        c.ask("write home.gone 1")
        c.ask("delete home.gone")
        before = read(c)
        checks("the global state keeps what was written", before == values, different(values, before))
        path = os.path.join(daemon.data, "state", "global.json")
        # Se guarda cada 2 s, no con cada cambio: se espera a que esté.
        until(lambda: os.path.exists(path) and "home.line" in open(path).read())
    daemon.kill()
    daemon.start()
    with ask() as c:
        checks("the global state survives a crash", read(c) == values, different(values, read(c)))
        checks("a deleted key does not come back", c.ask("read home.gone")["exists"] is False)
        c.ask('write home.true "just before stopping"')
    values["home.true"] = '"just before stopping"'
    daemon.stop()
    daemon.start()
    with ask() as c:
        checks("a normal stop saves the last change", read(c) == values, different(values, read(c)))


def run(daemon, checks, _):
    kinds(daemon, checks)
    damaged(daemon, checks, interrupted(daemon, checks))
    thrown(daemon, checks)
    global_state(daemon, checks)


if __name__ == "__main__":
    main("module data", run)
