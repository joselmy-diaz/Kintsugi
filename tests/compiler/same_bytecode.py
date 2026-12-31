"""¿Compilan igual dos kintsugictl? Para reorganizar el compilador (piece.y,
compiler/, modules/...) sin cambiar nada de lo que sale de él.

uso: same_bytecode.py VIEJO NUEVO [--broken N] [ARCHIVO.pz...]

Compila con los dos todos los .pz de examples/, lib/, ctl/ y tests/ y compara,
de cada uno, el .kbc byte a byte, su .map (líneas y nombres para los errores),
los mensajes y el código de salida. Con --broken N compila además N versiones
estropeadas de cada archivo (siempre las mismas): así se comparan también los
errores de sintaxis. Sin archivos, todos.

El .kbc no lleva rutas ni fechas: la cabecera tiene la versión, el tipo y los
imports. Las rutas de los .map y de los mensajes se quitan al comparar. Cada
uno compila en su propia carpeta, con otro nombre: si algo de la ruta acabara
en el .kbc, se vería (con el mismo kintsugictl dos veces es la prueba
CompilerReproducible). Los dos usan los .pz de este árbol, también lib/.

No se guarda una huella en el repositorio porque cambiaría con cada ejemplo o
mejora del compilador. Antes de reorganizar, se compila aparte el commit de
partida; no basta con copiar el ejecutable, que busca sus .so donde se compiló:

  git worktree add /tmp/before HEAD
  rmdir /tmp/before/kit/DataCore; ln -s "$PWD/kit/DataCore" /tmp/before/kit/DataCore
  (cd /tmp/before && cmake --preset release && cmake --build --preset release)
  python3 tests/compiler/same_bytecode.py /tmp/before/out/build/release/kintsugictl \\
      out/build/release/kintsugictl --broken 5
  git worktree remove --force /tmp/before
"""
import os, random, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FOLDERS = ["examples", "lib", "ctl", "tests"]


def programs():
    for folder in FOLDERS:
        for path, dirs, files in os.walk(os.path.join(ROOT, folder)):
            dirs.sort()
            for f in sorted(files):
                if f.endswith(".pz"):
                    yield os.path.relpath(os.path.join(path, f), ROOT)


def break_it(text, seed):
    """El programa con un trozo de menos, repetido o cambiado de sitio."""
    r = random.Random(seed)
    pieces = re.findall(r"\w+|\s+|[^\w\s]", text)
    if len(pieces) < 4:
        return text + "("
    i = r.randrange(len(pieces) - 1)
    kind = r.randrange(4)
    if kind == 0:
        del pieces[i:i + r.randint(1, 3)]
    elif kind == 1:
        pieces.insert(i, pieces[i])
    elif kind == 2:
        j = r.randrange(len(pieces))
        pieces[i], pieces[j] = pieces[j], pieces[i]
    else:
        pieces.insert(i, r.choice(list("(){}[];,.\"'<>=!#?:") + ["return", "function", "await", "import"]))
    return "".join(pieces)


class Compiler:
    def __init__(self, ctl, folder):
        self.ctl, self.folder = os.path.abspath(ctl), folder
        for name in FOLDERS:
            shutil.copytree(os.path.join(ROOT, name), os.path.join(folder, name),
                            ignore=shutil.ignore_patterns("*.kbc", "*.kbc.map", "__pycache__"))
        os.mkdir(os.path.join(folder, "out"))
        # Sin la configuración de quien lo ejecuta, y con el descriptor de Trama de las pruebas.
        self.env = dict(os.environ, HOME=folder, XDG_CONFIG_HOME=os.path.join(folder, "none"), NO_COLOR="1", TERM="dumb",
                        TSAN_OPTIONS=os.environ.get("TSAN_OPTIONS", "") + " atexit_sleep_ms=0",
                        KINTSUGI_LIB=os.path.join(folder, "lib"), KINTSUGI_PLUGIN_PATH=os.path.join(folder, "tests/plugins"))

    def compile(self, name, broken=None):
        """Todo lo que se ve de compilar un archivo."""
        source, text = os.path.join(self.folder, name), None
        if broken is not None:
            # Junto al original, para que encuentre lo que importa.
            with open(source, newline="") as f:
                text = break_it(f.read(), f"{name} {broken}")
            source = f"{source[:-3]}__broken{broken}.pz"
            with open(source, "w", newline="") as f:
                f.write(text)
        relative = os.path.relpath(source, self.folder)
        out = os.path.join("out", relative.replace("/", "+")[:-3] + ".kbc")
        try:
            r = subprocess.run([self.ctl, "-i", "-o", out, relative], cwd=self.folder, env=self.env, timeout=120,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            result = {"exit code": r.returncode, "messages": self.without_folder(r.stdout)}
        except subprocess.TimeoutExpired:
            result = {"exit code": "timeout", "messages": b""}
        for what, path in ("bytecode", out), ("lines (.map)", out + ".map"):
            path = os.path.join(self.folder, path)
            if os.path.exists(path):
                with open(path, "rb") as f:
                    data = f.read()
                result[what] = self.without_folder(data) if what != "bytecode" else data
                os.remove(path)
        if broken is not None:
            os.remove(source)
        return result, text

    def without_folder(self, data):
        # También la de los plugins de cada compilación, que sale en algún mensaje.
        plugins = os.path.join(os.path.dirname(self.ctl), "plugins")
        return data.replace(self.folder.encode(), b"$ROOT").replace(plugins.encode(), b"$PLUGINS")


def main():
    args = sys.argv[1:]
    broken = 0
    if "--broken" in args:
        at = args.index("--broken")
        broken = int(args[at + 1])
        del args[at:at + 2]
    if len(args) < 2:
        sys.exit(__doc__)
    names = [os.path.relpath(os.path.abspath(a), ROOT) for a in args[2:]] or list(programs())
    with tempfile.TemporaryDirectory(prefix="kintsugi-c.") as work:
        work = os.path.realpath(work)
        # Nombres de distinto largo.
        folders = [os.path.join(work, "a"), os.path.join(work, "another", "folder")]
        old, new = (Compiler(ctl, f) for ctl, f in zip(args, folders))
        jobs = [(n, b) for n in names for b in [None, *range(broken)]]

        def both(job):
            return job, old.compile(*job), new.compile(*job)
        different = compiled = 0
        with ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
            for (name, b), (a, text), (z, _) in pool.map(both, jobs):
                compiled += "bytecode" in a
                changed = [k for k in {**a, **z} if a.get(k) != z.get(k)]
                crashed = [r["exit code"] for r in (a, z) if r["exit code"] == "timeout" or r["exit code"] < 0
                           or b"Sanitizer" in r["messages"]]
                if not changed and not crashed:
                    continue
                different += 1
                print(f"DIFFERENT {name}" + ("" if b is None else f" (broken {b})") + ": " + ", ".join(changed or ["it crashes"]))
                for r in a, z:
                    print(f"  exit {r['exit code']}, {len(r.get('bytecode', b''))} bytes\n    "
                          + r["messages"].decode(errors="replace")[-1500:].strip().replace("\n", "\n    "))
                if text is not None:
                    kept = os.path.join(tempfile.gettempdir(), f"broken-{b}-{os.path.basename(name)}")
                    with open(kept, "w", newline="") as f:
                        f.write(text)
                    print(f"  the program: {kept}")
    print(f"{len(jobs)} programs, {compiled} with bytecode, {different} different")
    # Que no salga bien por no haber compilado nada.
    if not args[2:] and compiled < 100:
        sys.exit("too few programs compiled")
    sys.exit(1 if different else 0)


main()
