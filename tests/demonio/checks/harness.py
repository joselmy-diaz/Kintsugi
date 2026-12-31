"""Lo común de las pruebas del demonio en Python: un demonio de prueba con su
propia carpeta y su propio socket (nunca el del sistema), kintsugictl contra él y
conexiones que hablan su protocolo.

Las pruebas no esperan un tiempo fijo: until() repite una pregunta hasta que
se cumple, y falla a los 60 s.
"""
import json, os, shutil, signal, socket, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPTS = os.path.join(HERE, "scripts")
PATIENCE = 60.0   # solo se agota si algo va mal (con TSan todo es más lento)


class Checks:
    """Cuenta lo que pasa y lo que no; finish() es el código de salida."""

    def __init__(self, name):
        self.name, self.passed, self.failed = name, 0, 0

    def __call__(self, what, ok, detail=""):
        if ok:
            self.passed += 1
            print(f"  ok   {what}", flush=True)
        else:
            self.failed += 1
            print(f"  MAL  {what}" + (f"\n       {detail}" if detail != "" else ""), flush=True)
        return ok

    def finish(self):
        print(f"{self.name}: {self.passed} ok, {self.failed} failed")
        return 1 if self.failed else 0


def until(question, seconds=PATIENCE):
    """El primer valor verdadero que dé question(), o el último que dio."""
    end = time.monotonic() + seconds
    while True:
        value = question()
        if value or time.monotonic() > end:
            return value
        time.sleep(0.02)


class Connection:
    def __init__(self, path, sock=None):
        self.sock = sock or socket.socket(socket.AF_UNIX)
        self.sock.settimeout(PATIENCE)
        if not sock:
            self.sock.connect(path)
        self.data = b""

    def send(self, order):
        self.sock.sendall((order + "\n").encode())

    def line(self):
        """La siguiente respuesta, tal cual, o None si el demonio cerró."""
        while b"\n" not in self.data:
            try:
                more = self.sock.recv(65536)
            except ConnectionError:
                more = b""
            if not more:
                return None
            self.data += more
        line, self.data = self.data.split(b"\n", 1)
        return line.decode()

    def ask(self, order):
        self.send(order)
        line = self.line()
        return json.loads(line) if line is not None else None

    def close(self):
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


class Daemon:
    """kintsugid con --data en una carpeta temporal."""

    def __init__(self, ctl, kintsugid, installer):
        self.ctl, self.kintsugid = ctl, kintsugid
        self.work = tempfile.mkdtemp(prefix="kintsugi-d.")   # corta: la ruta del socket tiene un máximo
        self.data = os.path.join(self.work, "data")
        self.socket = os.path.join(self.data, "kintsugi.sock")
        self.output = os.path.join(self.work, "daemon.out")
        self.process = None
        self.bad_exits = []
        os.mkdir(self.data)
        os.mkdir(os.path.join(self.work, "tmp"))
        self.env = dict(os.environ, KINTSUGI_DATA=self.data, KINTSUGI_SOCKET=self.socket,
                        KINTSUGI_INSTALLER=installer, KINTSUGI_CLI=ctl, NO_COLOR="1",
                        TMPDIR=os.path.join(self.work, "tmp"))
        # TSan duerme 1 s al terminar cada proceso: aquí son decenas de kintsugictl.
        self.env["TSAN_OPTIONS"] = os.environ.get("TSAN_OPTIONS", "") + " atexit_sleep_ms=0"
        for name in ("KINTSUGI_REMOTE", "KINTSUGI_REMOTE_TOKEN", "KINTSUGI_REMOTE_CA"):
            self.env.pop(name, None)

    def start(self, permissions="yes", *options):
        with open(self.output, "ab") as out:
            self.process = subprocess.Popen(
                [self.kintsugid, "--data", self.data, "--test-permissions", permissions, *options],
                env=self.env, stdin=subprocess.DEVNULL, stdout=out, stderr=out)

        # El socket existe antes de cargar los scripts: contesta cuando acaba.
        def answers():
            if self.process.poll() is not None:
                raise RuntimeError("the daemon ended when it started:\n" + self.log())
            try:
                with self.connect() as c:
                    return c.ask("hello")
            except OSError:
                return None
        if not until(answers):
            raise RuntimeError("the daemon does not answer")
        return self

    def connect(self):
        return Connection(self.socket)

    def _ended(self, expected):
        code = self.process.wait(PATIENCE)
        self.process = None
        if code not in expected:
            self.bad_exits.append(code)   # también un aviso de ASan, LSan o TSan
        return code

    def stop(self):
        """Parada normal (SIGTERM, como hace el sistema)."""
        if self.process:
            self.process.send_signal(signal.SIGTERM)
            return self._ended((0,))

    def kill(self):
        """Muerte brusca: el demonio no puede guardar ni despedirse."""
        self.process.kill()
        self._ended((-signal.SIGKILL,))

    def ended(self):
        """Espera a que termine solo (shutdown)."""
        return self._ended((0,))

    def run(self, *args, env=None, cwd=None):
        """kintsugictl ARGS...: (código, stdout + stderr)."""
        r = subprocess.run([self.ctl, *args], env=dict(self.env, **(env or {})), cwd=cwd or self.work,
                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, errors="replace", timeout=2 * PATIENCE)
        return r.returncode, r.stdout

    def popen(self, *args, env=None):
        return subprocess.Popen([self.ctl, *args], env=dict(self.env, **(env or {})), cwd=self.work,
                                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, errors="replace")

    def install(self, *names):
        """Instala scripts/NOMBRE.pz (el demonio tiene que estar en marcha)."""
        for name in names:
            target = os.path.join(self.work, name + ".pz")
            if not os.path.exists(target):
                shutil.copy(os.path.join(SCRIPTS, name + ".pz"), target)
            code, out = self.run("daemon", "install", name + ".pz", "--yes")
            if code:
                raise RuntimeError(f"install {name} gave {code}:\n{out}")

    def write(self, name, text):
        with open(os.path.join(self.work, name), "w") as f:
            f.write(text)
        return name

    def state_of(self, name):
        with self.connect() as c:
            for s in c.ask("status").get("scripts", []):
                if s["name"] == name:
                    return s["state"]

    def log(self):
        with open(self.output, errors="replace") as f:
            return f.read()

    def close(self, checks=None):
        """Para el demonio y borra su carpeta; un aviso de un sanitizer es un fallo."""
        try:
            self.stop()
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
            self.bad_exits.append("it did not stop")
        log = self.log() if os.path.exists(self.output) else ""
        clean = not self.bad_exits and "Sanitizer" not in log and "runtime error:" not in log
        if checks:
            checks("the daemon always ended well", clean, f"exits: {self.bad_exits}\n{log[-6000:]}")
        shutil.rmtree(self.work, ignore_errors=True)


def main(name, run):
    """uso de todas: PRUEBA.py kintsugictl kintsugid kintsugi-installer [opciones]"""
    if os.getuid() == 0:
        print("skipped: root does not need permissions, so there is nothing to check")
        sys.exit(77)
    checks = Checks(name)
    daemon = Daemon(*sys.argv[1:4])
    try:
        run(daemon, checks, sys.argv[4:])
    except Exception as e:
        import traceback
        traceback.print_exc()
        checks("no unexpected errors", False, f"{e}\n--- daemon\n{daemon.log()[-4000:]}")
    finally:
        daemon.close(checks)
    sys.exit(checks.finish())
