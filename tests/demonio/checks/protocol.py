"""El protocolo del demonio, orden a orden: manda lo que dice protocol.txt y
compara cada respuesta, letra por letra, con la que está escrita allí.

uso: protocol.py kintsugictl kintsugid kintsugi-installer [--update]

--update vuelve a escribir las respuestas de protocol.txt (las líneas `a<`)
con las que da este demonio; después hay que leer el diff: cada línea que
cambia es un cambio del protocolo.

protocol.txt:
  # comentario
  == MODO [gateway|other-gateway]: TÍTULO    un demonio nuevo; MODO es --test-permissions
  @ b < a       la conexión b es de un proceso hijo del de a
  @ b = a       la conexión b es del mismo proceso que a
  a> ORDEN      a manda la orden (la primera vez, a se conecta en un proceso propio)
  a< RESPUESTA  la siguiente línea que recibe a (`closed`: el demonio cerró)
  a~ ORDEN => TEXTO    a repite la orden hasta que la respuesta contenga TEXTO

Los permisos temporales son de cada proceso: por eso cada conexión sin
relación con otra vive en el suyo.

En las órdenes, $PID(a) es el PID de a, $GRANT el último pase, $TOKEN(x) el
token remoto x, $X(n) n letras, $NEST(n) un arreglo de n niveles y $NL un salto
de línea (dos órdenes en un solo envío). En las respuestas, lo que cambia cada vez (PID, tiempos, sha256...) se sustituye:
ver stable().
"""
import json, os, re, shutil, socket, time
from harness import HERE, Connection, main, until

BOOK = os.path.join(HERE, "protocol.txt")
# Todas las órdenes del demonio. Una nueva se añade aquí y en protocol.txt.
OPEN = ["hello", "read", "write", "delete", "wait", "modules", "module_get", "module_call"]
LOCAL = ["status", "people", "audit", "system", "logs", "follow", "permissions", "reload", "stop", "start", "shutdown", "request", "delegate",
         "inherit", "run", "memory", "memory_get", "memory_set", "pair-open"]
TOKENS = {
    "phone": ["state.read home.*", "state.write home.*", "state.delete home.*", "modules.use store"],
    "poor": ["state.read other.*"],
    "gone": ["state.read home.*"],
}


class Process:
    """Un proceso que abre conexiones con el demonio y las da a la prueba."""

    def __init__(self, sock, pid, ours=False):
        self.sock, self.pid, self.ours = sock, pid, ours

    def end(self):
        # Una orden y no solo cerrar: los procesos creados después tienen copia del socket.
        try:
            self.sock.sendall(b"end")
        except OSError:
            pass   # ya terminó: no pudo conectarse
        self.sock.close()
        if self.ours:
            os.waitpid(self.pid, 0)

    @staticmethod
    def fork(close=()):
        ours, theirs = socket.socketpair()
        pid = os.fork()
        if pid == 0:
            ours.close()
            for s in close:
                s.close()
            Process._serve(theirs)
        theirs.close()
        return ours, pid

    @staticmethod
    def _serve(sock):
        try:
            while (order := sock.recv(200)) not in (b"", b"end"):
                if order == b"fork":
                    child, pid = Process.fork([sock])
                    socket.send_fds(sock, [str(pid).encode()], [child.fileno()])
                    child.close()
                else:
                    s = socket.socket(socket.AF_UNIX)
                    s.connect(order.decode())
                    socket.send_fds(sock, [b"ok"], [s.fileno()])
                    s.close()
        finally:
            os._exit(0)

    @classmethod
    def new(cls):
        return cls(*cls.fork(), ours=True)

    def _ask(self, order):
        self.sock.sendall(order)
        data, fds, _, _ = socket.recv_fds(self.sock, 200, 1)
        return data, socket.socket(fileno=fds[0])

    def child(self):
        pid, sock = self._ask(b"fork")
        return Process(sock, int(pid))

    def connect(self, path):
        return Connection(path, self._ask(path.encode())[1])


class Book:
    """Una sección de protocol.txt contra un demonio."""

    def __init__(self, daemon, tokens):
        self.daemon, self.tokens = daemon, tokens
        self.connections, self.processes = {}, {}
        self.grant, self.following = "", set()

    def connection(self, name, process=None):
        if name not in self.connections:
            self.processes[name] = process or Process.new()
            self.connections[name] = self.processes[name].connect(self.daemon.socket)
        return self.connections[name]

    def expand(self, text):
        text = re.sub(r"\$PID\((\w+)\)", lambda m: str(self.processes[m[1]].pid), text)
        text = re.sub(r"\$TOKEN\((\w+)\)", lambda m: self.tokens[m[1]], text)
        text = re.sub(r"\$X\((\d+)\)", lambda m: "x" * int(m[1]), text)
        text = re.sub(r"\$NEST\((\d+)\)", lambda m: "[" * int(m[1]) + "]" * int(m[1]), text)
        return text.replace("$NL", "\n").replace("$GRANT", self.grant)

    def stable(self, line):
        """La respuesta sin lo que cambia de una vez a otra."""
        if line is None:
            return "closed"
        line = sorted_scripts(line)
        found = re.search(r'"grant":"([0-9a-f]{64})"', line)
        if found:
            self.grant = found[1]
        for name, process in self.processes.items():
            line = re.sub(rf"(?<!\d){process.pid}(?!\d)", f"$PID({name})", line)
        line = re.sub(r'"daemon":"kintsugi","pid":\d+', '"daemon":"kintsugi","pid":N', line)
        line = re.sub(r'"ok":true,"pid":\d+,"uptime_s"', '"ok":true,"pid":N,"uptime_s"', line)
        line = re.sub(r'"(uptime_s|instructions|cpu_ms|expires)":[\d.]+', r'"\1":N', line)
        line = re.sub(r'"([0-9a-f]{64})"', '"HEX64"', line)
        line = re.sub(r"x{50,}", lambda m: f"$X({len(m[0])})", line)
        line = re.sub(r'"(by|installed)":"[^"]*"', r'"\1":"..."', line)
        line = re.sub(r'"uid":\d+', '"uid":N', line)
        line = re.sub(r'"time":"[^"]*","who":"user\.[^"]*"', '"time":"...","who":"user.ME"', line)
        line = re.sub(r'"since":\d+', '"since":N', line)
        # El registro del demonio y lo que comparten sus VMs no son parte del protocolo.
        line = re.sub(r'("name":"daemon","lines":)\[".*"\]', r"\1[...]", line)
        # Del registro de un script, solo lo que escribe él.
        line = re.sub(r'"\[\d\d:\d\d:\d\d\] [^"]*",?', "", line)
        # La posición en el bytecode de un error depende del compilador.
        line = re.sub(r"\[\d{4}\] ", "[N] ", line)
        line = re.sub(r'"root":\[\{"name":.*?\}\]', '"root":[...]', line)
        return line

    def end(self):
        """Nadie recibe una respuesta de más. Devuelve los problemas."""
        problems = []
        for name, c in self.connections.items():
            try:
                c.send("hello")
                line = c.line()
                while name in self.following and line and '"lines"' in line:
                    line = c.line()
            except (OSError, ValueError):
                line = None
            if line is not None and '"daemon":"kintsugi"' not in line and '"code":"remote"' not in line \
                    and '"code":"revoked"' not in line:
                problems.append(f"{name} had one more answer: {line[:300]}")
            c.close()
        for p in set(self.processes.values()):
            p.end()
        return problems


def sorted_scripts(line):
    """Los scripts salen en el orden en que los da la carpeta: aquí, por nombre."""
    for key in "scripts", "installed":
        at = line.find(f'"{key}":[')
        if at >= 0:
            at = line.index("[", at)
            found, end = json.JSONDecoder().raw_decode(line, at)
            found.sort(key=lambda s: s["name"])
            line = line[:at] + json.dumps(found, ensure_ascii=False, separators=(",", ":")) + line[end:]
    return line


def serving(daemon, since):
    """Los scripts instalados ya están en su sitio (también si no se puede preguntar)."""
    def ready():
        with open(os.path.join(daemon.data, "daemon.log"), errors="replace") as f:
            f.seek(since)
            log = f.read()
        return "store: serving" in log and "ticker: started" in log
    return until(ready)


def play(daemon, checks, update):
    tokens = prepare(daemon)
    template = os.path.join(daemon.work, "template")
    shutil.copytree(daemon.data, template, ignore=shutil.ignore_patterns("*.sock"))
    with open(BOOK) as f:
        lines = f.read().split("\n")
    out, book, title, bad = [], None, "", []
    used = {}

    def finish():
        if not book:
            return
        bad.extend(book.end())
        checks(title, not bad, "\n       ".join(bad))
        if daemon.process:
            daemon.stop()

    def start(line):
        mode, title = re.fullmatch(r"== ([^:]+): (.+)", line).groups()
        mode, *rest = mode.split()
        shutil.rmtree(daemon.data)
        shutil.copytree(template, daemon.data)
        gateway = {"gateway": os.getuid(), "other-gateway": os.getuid() + 1}.get(rest[0]) if rest else None
        since = os.path.getsize(os.path.join(daemon.data, "daemon.log"))
        daemon.start(mode, *(["--gateway-user", str(gateway)] if gateway else []))
        serving(daemon, since)
        return title, "gateway" if rest == ["gateway"] else mode

    def step(line, number):
        """Una línea de la sección; devuelve la que va en su sitio."""
        if line.startswith("@"):
            name, relation, other = line[1:].split()
            process = book.processes[other]
            book.connection(name, process.child() if relation == "<" else process)
        elif m := re.fullmatch(r"(\w+)([><~]) ?(.*)", line):
            name, what, text = m.groups()
            c = book.connection(name)
            if what == ">":
                order = (text.split() or [""])[0]
                used.setdefault(kind, set()).add(order)
                if order == "follow":
                    book.following.add(name)
                c.send(book.expand(text))
            elif what == "<":
                got = book.stable(c.line())
                if got != text and not update:
                    bad.append(f"protocol.txt:{number}: {name}\n         expected {text}\n         got      {got}")
                return f"{name}< {got}"
            else:
                order, wanted = text.split(" => ")

                def asked():
                    c.send(book.expand(order))
                    return wanted in book.stable(c.line())
                if not until(asked):
                    bad.append(f"protocol.txt:{number}: {order} never gave {wanted}")
        return line

    kind, lost = "", False
    for number, line in enumerate(lines, 1):
        if line.startswith("=="):
            finish()
            book, bad, lost = Book(daemon, tokens), [], False
            title, kind = start(line)
        elif not lost:
            try:
                line = step(line, number)
            except (OSError, IndexError, KeyError) as e:
                # Sin demonio o sin respuesta, lo que queda de la sección no dice nada.
                bad.append(f"protocol.txt:{number}: {line}: {type(e).__name__} {e}")
                lost = True
        out.append(line)
    finish()
    if update:
        with open(BOOK, "w") as f:
            f.write("\n".join(out))
        print("protocol.txt written: read its diff")
    # Que protocol.txt no se deje ninguna.
    every = set(OPEN + LOCAL)
    for kind, orders in {"yes": every, "no": every - {"hello", "modules"}, "gateway": every}.items():
        missing = sorted(orders - used.get(kind, set()))
        checks(f"every order is tried with {kind}", not missing, str(missing))


def prepare(daemon):
    """Los scripts y los tokens de protocol.txt. Devuelve los tokens."""
    daemon.start()
    daemon.install("store", "ticker", "plain_app", "reader_app", "broken_app")
    tokens = {}
    for name, permissions in TOKENS.items():
        allow = [a for p in permissions for a in ("--allow", p)]
        code, out = daemon.run("daemon", "remote", "add", name, *allow, "--yes")
        found = re.search(r"^\s*([A-Za-z0-9+/=]{100,})\s*$", out, re.M)
        if code or not found:
            raise RuntimeError(f"remote add {name}: {code}\n{out}")
        tokens[name] = found[1]
    os.remove(os.path.join(daemon.data, "remote", "gone.json"))
    daemon.stop()
    with open(os.path.join(daemon.data, "scripts", "broken_app.pz"), "a") as f:
        f.write("// changed\n")
    return tokens


def limits(daemon, checks):
    """Lo que no cabe en protocol.txt: varias órdenes en un envío y los topes."""
    daemon.start("requests")
    with daemon.connect() as c:
        c.sock.sendall(b"hello\r\n\n   \n \thello\nbogus\nhello\n")
        kinds = [json.loads(c.line()).get("code", "ok") for _ in range(4)]
        checks("several orders at once are answered in order", kinds == ["ok", "ok", "command", "ok"], str(kinds))
        c.sock.sendall(b"hel")
        c.sock.sendall(b"lo\n")
        checks("an order in two pieces", '"ok":true' in c.line())
    with daemon.connect() as c:
        c.sock.sendall(b"hello\nhello")
        c.sock.shutdown(socket.SHUT_WR)
        checks("an order without its line break is not run", '"ok":true' in c.line() and c.line() is None)

    # Más que dos segundos enteros: aunque cambie el segundo, alguno se pasa.
    for order, top in ("hello", 100), ("module_get nope x", 2000):
        with daemon.connect() as c:
            n = top * 2 + 1
            c.send("request modules.use nope")
            c.line()
            seen = set()
            end = time.monotonic() + 30
            while time.monotonic() < end and "limit" not in seen:
                c.sock.sendall((order + "\n").encode() * n)
                for _ in range(n):
                    answer = json.loads(c.line())
                    if answer.get("code") == "limit":
                        seen |= {"limit", answer["error"]}
            checks(f"at most {top} per second: {order.split()[0]}",
                   f"too many requests (at most {top} per second)" in seen, str(seen))

    many = []

    def sixteen():
        # Las de antes dejan su sitio cuando el demonio ve que se cerraron.
        while len(many) < 16:
            c = daemon.connect()
            try:
                ok = c.ask("hello")["ok"]
            except OSError:
                ok = False
            if not ok:
                c.close()
                return False
            many.append(c)
        return True
    checks("16 connections", until(sixteen))
    with daemon.connect() as c:
        checks("the 17th is refused",
               c.line() == '{"version":1,"ok":false,"code":"limit","error":"too many connections (at most 16)"}'
               and c.line() is None)
    for c in many:
        c.close()

    def fits():
        with daemon.connect() as c:
            try:
                return c.ask("hello")["ok"]
            except OSError:
                return False
    checks("they leave their place when they close", until(fits))
    with daemon.connect() as c:
        c.sock.setblocking(False)
        sent, block = 0, b"x" * 65536
        def full():
            nonlocal sent
            try:
                while sent < 4 << 20:
                    sent += c.sock.send(block)
            except BlockingIOError:
                return False
            except OSError:
                pass
            return True
        until(full)
        c.sock.settimeout(60)
        checks("a line without end closes the connection", c.line() is None or c.line() is None)
    with daemon.connect() as c:
        checks("and the daemon goes on", c.ask("hello")["ok"])

    # A quien se está cerrando no se le espera siempre, ni se le lee más.
    daemon.write("talker.pz", '!# module\n!# export big\nfunction big() { return "x".repeat(60000); }\n')
    daemon.install("talker")
    until(lambda: daemon.state_of("talker") == "serving")
    with daemon.connect() as c:
        c.ask("request modules.use talker")
        c.sock.sendall(b"module_call talker big []\n" * 20)   # 1,2 MB que no lee
        time.sleep(1)
        began = time.monotonic()
        c.sock.setblocking(False)
        def closed():   # una línea sin fin: se le cierra, con la respuesta a medias
            try:
                while True:
                    c.sock.send(block)
            except BlockingIOError:
                return False
            except OSError:
                return True
        checks("who does not read is closed all the same", until(closed, 20), time.monotonic() - began)
        checks("and not before its time", time.monotonic() - began > 3, time.monotonic() - began)
    daemon.stop()


def run(daemon, checks, options):
    play(daemon, checks, "--update" in options)
    limits(daemon, checks)


if __name__ == "__main__":
    main("protocol", run)
