#!/usr/bin/env python3
"""El depurador (kintsugictl debug), manejado como lo haría un editor.  debug.py KINTSUGICTL"""
import json, os, subprocess, sys, tempfile, time

KINTSUGICTL = os.path.abspath(sys.argv[1])
HERE = os.path.dirname(os.path.abspath(__file__))
APP, TOOL = HERE + "/app.pz", HERE + "/lib/tool.pz"
failed = 0


def check(name, got, want):
    global failed
    if got == want:
        print("ok  ", name)
    else:
        failed += 1
        print("FAIL", name, "\n   got: ", got, "\n   want:", want)


class Session:
    def __init__(self, breaks, *args, app=APP):
        self.dir = tempfile.mkdtemp(prefix="kintsugi-debug-")
        self.at = 0
        self.tell("breakpoints", files=breaks)
        self.program = subprocess.Popen([KINTSUGICTL, "debug", "--control", self.dir, app, "--", *args],
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.breaks = self.event("breakpoints")["files"]

    def tell(self, what, **more):
        with open(self.dir + "/orders", "a") as f:
            f.write(json.dumps({"do": what, **more}) + "\n")

    def event(self, kind):
        end = time.time() + 60
        while time.time() < end:
            if os.path.exists(self.dir + "/events"):
                with open(self.dir + "/events", "rb") as f:
                    f.seek(self.at)
                    line = f.readline()
                if line.endswith(b"\n"):
                    self.at += len(line)
                    e = json.loads(line)
                    if e["event"] != kind:
                        raise SystemExit(f"FAIL expected {kind}, got {e}")
                    return e
            elif self.program.poll() is not None:
                raise SystemExit("FAIL it ended: " + self.program.stdout.read())
            time.sleep(0.002)
        self.program.kill()
        raise SystemExit(f"FAIL no {kind} event; it wrote: " + self.program.stdout.read())

    def stop(self, what):
        """Pide seguir y devuelve dónde se para: (línea, motivo, función)."""
        self.tell(what)
        self.last = e = self.event("stopped")
        return e["line"], e["reason"], e["stack"][0]["function"]

    def locals(self, frame=0):
        self.tell("scopes", frame=frame)
        self.scopes = self.event("scopes")
        return {v["name"]: v["text"] for v in self.scopes["locals"]}

    def end(self, what="continue"):
        self.tell(what)
        code = self.event("exited")["code"]
        out = self.program.communicate(timeout=60)[0]
        for name in ("orders", "events"):
            os.unlink(f"{self.dir}/{name}")
        os.rmdir(self.dir)
        return code, self.program.returncode, out


# Puntos de parada, también en otro archivo; uno en una línea vacía va a la siguiente.
s = Session({APP: [9, 900], TOOL: [2]})
check("where they really are", s.breaks, {APP: [[9, 10], [900, 0]], TOOL: [[2, 3]]})
check("stops at the first", s.stop("continue"), (10, "breakpoint", "add"))
check("stack", [(f["function"], f["line"]) for f in s.last["stack"]], [("add", 10), ("(program)", 13)])
check("locals", s.locals(), {"a": "0", "b": "1", "sum": "1"})
g = {v["name"]: v for v in s.scopes["globals"]}
check("globals without functions", [n for n in ("total", "person", "add", "twice") if n in g], ["total", "person"])
check("an object in one line", g["person"]["text"], '{name: "Añá 😀", nested: {…}, tags: [… 2]}')
s.tell("values", ref=g["person"]["ref"])
v = s.event("values")
check("what is inside", [(x["name"], x["text"], x["type"]) for x in v["values"]],
      [("name", '"Añá 😀"', "text"), ("nested", "{deep: true}", "object"), ("tags", '["a", "b"]', "array")])
s.tell("values", ref=g["numbers"]["ref"], **{"from": 400})
v = s.event("values")
check("a long array, in parts", (v["total"] >= 500, v["values"][0]["name"], len(v["values"]) == v["total"] - 400), (True, "400", True))
check("the program itself has no locals", s.locals(1), {})
check("again", s.stop("continue"), (10, "breakpoint", "add"))
check("other locals", s.locals(), {"a": "1", "b": "2", "sum": "3"})
s.tell("breakpoints", files={TOOL: [3]})
s.event("breakpoints")
check("a breakpoint in a module", s.stop("continue"), (3, "breakpoint", "twice"))
check("called from a function without a name", [f["function"] for f in s.last["stack"]], ["twice", "(anonymous)", "(program)"])
s.tell("breakpoints", files={})
s.event("breakpoints")
check("an error stops it", s.stop("continue"), (34, "error", "(program)"))
check("and says which", "missing_name" in s.last["message"], True)
code, real, out = s.end()
check("exit code", (code, real), (3, 3))
check("the program is the same", "out: 6 2 2 7 0" in out and "caught" in out, True)

# Paso a paso.
s = Session({APP: [13]}, "one")
check("a loop", s.stop("continue"), (13, "breakpoint", "(program)"))
check("over a call", s.stop("over"), (13, "breakpoint", "(program)"))
check("into it", s.stop("in"), (8, "step", "add"))
check("next line, without the empty one", s.stop("over"), (10, "step", "add"))
check("back to who called", s.stop("over"), (13, "step", "(program)"))
check("another turn", s.stop("over"), (13, "breakpoint", "(program)"))
s.tell("breakpoints", files={})
s.event("breakpoints")
s.stop("in")
check("out of a function", s.stop("out"), (13, "step", "(program)"))
check("after the loop", s.stop("over"), (15, "step", "(program)"))
check("a call of several lines is made in its last one", s.stop("in"), (18, "step", "(program)"))
check("into the function of a map", s.stop("in"), (16, "step", "(anonymous)"))
s.tell("breakpoints", files={APP: [24, 29]})
s.event("breakpoints")
check("counter", s.stop("continue"), (24, "breakpoint", "counter"))
check("a variable that another function changes", s.locals()["count"], "2")
check("after an await", s.stop("continue"), (29, "breakpoint", "later"))
check("arguments and exit code", (lambda e: (e[0], "seven" not in e[2], " 1\n" in e[2]))(
    (s.stop("continue"), s.end())[1]), (3, True, True))

# La primera instrucción de un programa sin funciones.
first = tempfile.NamedTemporaryFile("w", suffix=".pz", delete=False)
first.write("console.log(1);\nconsole.log(2);\n")
first.close()
s = Session({first.name: [1]}, app=first.name)
check("the very first instruction", s.stop("continue"), (1, "breakpoint", "(program)"))
check("and the next", s.stop("over"), (2, "step", "(program)"))
check("no error, code 0", s.end()[0], 0)
os.unlink(first.name)

# Pararlo cuando ya corre, y poner un punto entonces.
loop = tempfile.NamedTemporaryFile("w", suffix=".pz", delete=False)
loop.write("var go = true;\nvar n = 0;\nfunction step() {\n    n += 1;\n}\nwhile (go) {\n    step();\n    [1].map(x => x);\n}\n")
loop.close()
s = Session({}, app=loop.name)
s.tell("continue")
time.sleep(0.3)
check("pause", s.stop("pause")[1], "pause")
s.tell("continue")
time.sleep(0.1)
s.tell("breakpoints", files={loop.name: [4]})
s.event("breakpoints")
check("a breakpoint while it runs", (s.event("stopped")["line"]), 4)
# Si quien lo maneja se va, el programa sigue.
s.tell("continue")
for name in ("orders", "events"):
    os.unlink(f"{s.dir}/{name}")
time.sleep(0.3)
check("it goes on alone", s.program.poll(), None)
s.program.kill()
s.program.wait()
os.rmdir(s.dir)
os.unlink(loop.name)
# Parado, acaba sin ejecutar nada más.
s = Session({APP: [13]})
s.stop("continue")
for name in ("orders", "events"):
    os.unlink(f"{s.dir}/{name}")
check("stopped, it ends there", (s.program.wait(timeout=30), "out:" in s.program.stdout.read()), (1, False))
os.rmdir(s.dir)

# Lo que no vale.
def fails(*args):
    r = subprocess.run([KINTSUGICTL, *args], capture_output=True, text=True, timeout=60)
    return r.returncode, (r.stdout + r.stderr).strip()

shared = tempfile.mkdtemp()
os.chmod(shared, 0o755)
check("a folder that others can open", (lambda r: (r[0], "chmod 700" in r[1]))(fails("debug", "--control", shared, APP)), (1, True))
os.rmdir(shared)
check("without a folder", fails("debug", APP)[0], 1)
check("--control without debug", fails("--control", "/tmp", APP)[0], 1)
sys.exit(1 if failed else 0)
