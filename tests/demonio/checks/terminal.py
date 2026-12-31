"""Una terminal de este equipo para otro (`terminal open`, kintsugictl remote terminal): solo si se encendió en el
propio equipo y con el permiso terminal.open. La abre kintsugi-installer terminal, que lo comprueba por su cuenta
aunque el demonio mienta. La shell de la prueba es /bin/sh, en una carpeta suya.

uso: terminal.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import array, base64, fcntl, getpass, json, os, pty, re, select, socket, struct, subprocess, sys, termios, threading, time
from access import enter, token
from gateway import CLOSE, PING, PONG, TEXT, Peer, frame
from harness import main, until
from pairing import as_gateway, start


def alive(pid):
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError:
        return False


class Terminal:
    """La orden `terminal` en una conexión de la pasarela."""

    def __init__(self, daemon, key):
        self.c, _ = enter(daemon, key)
        self.c.sock.settimeout(20)
        self.text, self.exit, self.error = "", None, None

    def open(self, size="80 24"):
        return self.c.ask("terminal open " + size)

    def write(self, text):
        self.c.send("terminal write " + base64.b64encode(text.encode()).decode())

    def until(self, what):
        """Lee hasta que salga `what`, o hasta que acabe."""
        while what is None or what not in self.text:
            if not self.read():
                return what is None
        return True

    def read(self):
        """El siguiente mensaje. false: el demonio cerró."""
        line = self.c.line()
        if line is None:
            return False
        r = json.loads(line)
        if "data" in r:
            self.text += base64.b64decode(r["data"]).decode(errors="replace")
        elif "exit" in r:
            self.exit = r["exit"]
        elif not r["ok"]:
            self.error = r
        return True

    def pid(self):
        self.write("echo pid=$$=\n")
        while not (found := re.search(r"pid=(\d+)=", self.text)):
            before = len(self.text)
            if not self.until_more(before):
                raise RuntimeError("no shell: " + self.text[-500:])
        return int(found[1])

    def until_more(self, size):
        """Lee lo siguiente que salga."""
        while len(self.text) == size:
            if not self.read():
                return False
        return True


class Helper:
    """El ayudante sin el demonio delante."""

    def __init__(self, daemon, user=""):
        self.sock, his = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.sock.settimeout(30)
        self.process = subprocess.Popen(
            [sys.executable, "-c", "import os, sys; os.dup2(int(sys.argv[1]), 3); os.execv(sys.argv[2], sys.argv[2:])", str(his.fileno()),
             daemon.env["KINTSUGI_INSTALLER"], "--data", daemon.data, "terminal", user],   # sin sh: dash no pasa descriptores mayores que 9
            env=daemon.env, pass_fds=(his.fileno(),), stdin=subprocess.DEVNULL)
        his.close()

    def answer(self):
        data, extra, _, _ = self.sock.recvmsg(8192, socket.CMSG_SPACE(4))
        fds = array.array("i")
        for _, _, d in extra:
            fds.frombytes(d[:4])
        return data.decode(), list(fds)

    def ask(self, *parts, raw=None):
        self.sock.send(raw if raw is not None else b"".join(p.encode() + b"\0" for p in parts))
        return self.answer()

    def close(self):
        self.sock.close()
        return self.process.wait(30)


class Gateway(threading.Thread):
    """Lo que hace la pasarela: cada conexión, con la suya al demonio."""

    def __init__(self, daemon):
        super().__init__(daemon=True)
        self.daemon_, self.peers = daemon, []
        self.server = socket.create_server(("127.0.0.1", 0))
        self.url = "ws://127.0.0.1:%d/" % self.server.getsockname()[1]
        self.start()

    def run(self):
        while True:
            sock, _ = self.server.accept()
            threading.Thread(target=self.serve, args=(Peer(sock),), daemon=True).start()

    def serve(self, peer):
        c = None
        try:
            peer.accept()
            key = peer.text()
            with as_gateway():
                c = self.daemon_.connect()
                c.send("remote " + (key.decode() if isinstance(key, bytes) else key))
                first = c.line()
            peer.raw(frame(TEXT, first))
            self.peers.append(peer)

            def back():
                try:
                    c.sock.settimeout(None)
                    while (line := c.line()) is not None:
                        peer.raw(frame(TEXT, line))
                    peer.raw(frame(CLOSE, struct.pack(">H", 1008) + b"closed by the daemon"))
                except OSError:
                    pass   # alguno de los dos se fue
            threading.Thread(target=back, daemon=True).start()
            while True:
                opcode, data = peer.frame()
                if opcode == TEXT:
                    c.send(data.decode())
                elif opcode == PING:
                    peer.raw(frame(PONG, data))
                elif opcode == CLOSE:
                    break
        except OSError:
            pass
        finally:
            if c:
                try:
                    c.sock.shutdown(socket.SHUT_RDWR)   # el otro hilo está leyendo: close() no bastaría
                except OSError:
                    pass


class Client:
    """kintsugictl remote terminal, en una terminal."""

    def __init__(self, daemon, name, size=(100, 30)):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.chdir(daemon.work)
            time.sleep(0.2)   # que la terminal ya mida lo suyo
            os.execve(daemon.ctl, [daemon.ctl, "remote", "terminal", name], daemon.env)
        self.size(*size)
        self.text = ""

    def size(self, cols, rows):
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def write(self, text):
        data = text.encode()
        while data:
            data = data[os.write(self.fd, data):]

    def until(self, what, seconds=20):
        return self.match(re.escape(what), seconds) is not None

    def match(self, pattern, seconds=20):
        end = time.monotonic() + seconds
        while not re.search(pattern, self.text) and time.monotonic() < end:
            if not select.select([self.fd], [], [], 0.2)[0]:
                continue
            try:
                self.text += os.read(self.fd, 65536).decode(errors="replace")
            except OSError:
                break
        return re.search(pattern, self.text)

    def wait(self):
        self.until("\0never", 60)
        code = os.waitstatus_to_exitcode(os.waitpid(self.pid, 0)[1])
        os.close(self.fd)
        return code


def run(daemon, checks, options):
    daemon.kintsugid = options[0]
    home = os.path.join(daemon.work, "home")
    os.mkdir(home)
    daemon.env.update(HOME=home, KINTSUGI_SHELL="/bin/sh", XDG_CONFIG_HOME=os.path.join(home, "config"), ENV="", PS1="$ ")
    me = getpass.getuser()
    start(daemon)
    can = token(daemon, "laptop", "--allow", "terminal.open")
    cannot = token(daemon, "guest", "--allow", "modules.use *", "--allow", "system.view")
    boss = token(daemon, "boss", "--allow", "admin")

    # El interruptor, en este equipo.
    r = Terminal(daemon, can).open()
    checks("off until it is turned on here", r["code"] == "terminal_off" and "access terminal on" in r["error"], r)
    code, out = daemon.run("access", "terminal", "on", "--user", "root", "--yes")
    checks("never as root", code != 0, out)
    code, out = daemon.run("access", "terminal", "on", "--user", "nobody-here", "--yes")
    checks("nor as nobody", code != 0 and "no user called" in out, out)
    code, out = daemon.run("access", "terminal", "on", "--user", me, "--yes")
    checks("it is turned on with kintsugictl", code == 0 and "restart the daemon" in out and "boss, laptop" in out and "guest" not in out, out)
    r = Terminal(daemon, can).open()
    checks("it needs the daemon to start again, and says so", r["code"] == "terminal_off" and "restart the daemon there" in r["error"], r)
    daemon.write("greedy.pz", '!# permission terminal.open\nvar x = 1;\n')
    code, out = daemon.run("daemon", "install", "greedy.pz", "--yes")
    checks("a script cannot ask for it", code != 0 and "only for other computers" in out, out)
    daemon.stop()
    daemon.start("no", "--gateway-user", str(os.getuid() + 1))

    # La orden.
    r = Terminal(daemon, cannot).open()
    checks("without the permission, no", r["code"] == "no_permission", r)
    with daemon.connect() as d:
        r = d.ask("terminal open 80 24")
        checks("not for a program of this computer", r["ok"] is False, r)
    t = Terminal(daemon, can)
    bad = ("terminal", "terminal open", "terminal open 80", "terminal open 1 1", "terminal open 80 9999", "terminal open x y",
           "terminal write aGk=", "terminal resize 80 24", "terminal bogus")
    checks("what is badly written", all(t.c.ask(o)["code"] == "usage" for o in bad))
    r = t.open("90 25")
    checks("it opens, as the user that was chosen", r == {"version": 1, "ok": True, "user": me}, r)
    t.write("stty size; echo home=$HOME= ; id -un; tty; echo $TERM $0\n")
    checks("with its size, its folder and a login shell", t.until("xterm-256color -sh") and "25 90" in t.text and f"home={home}=" in t.text
           and f"\n{me}\r" in t.text and "/dev/pts/" in t.text, t.text)
    t.c.send("terminal resize 120 40")
    t.write("stty size\n")
    checks("it changes its size", t.until("40 120"), t.text)
    t.write("seq 1 60000 | tail -c 300000; echo do''ne\n")
    checks("a lot of text, whole", t.until("done\r\n") and all(f"\n{n}\r" in t.text for n in (20000, 35000, 59999, 60000)), len(t.text))
    pid = t.pid()
    t.c.send("terminal write ***")
    t.c.send("terminal open 80 24")
    t.write("echo a''fter\n")
    checks("one in each connection, and only base64", t.until("after") and t.error and "already has" in t.error["error"], t.error)
    entries = [json.loads(l) for l in open(os.path.join(daemon.data, "audit.log"))]
    checks("who opened it, and as whom", any(e["action"] == "terminal.open" and e["target"] == me and e["who"] == "remote.laptop" and e["done"] for e in entries)
           and any(e["action"] == "terminal.open" and not e["done"] for e in entries), entries[-5:])
    checks("nothing of what was written", "stty" not in daemon.log() and "stty" not in open(os.path.join(daemon.data, "audit.log")).read())
    t.write("exit 7\n")
    t.until(None)
    checks("its code, and the end", t.exit == 7 and not alive(pid), (t.exit, t.error))
    t = Terminal(daemon, can)
    t.open()
    pid = t.pid()
    t.c.close()
    checks("it ends with its connection", until(lambda: not alive(pid)))
    b = Terminal(daemon, boss)
    checks("admin has it too", b.open()["ok"])

    # Un programa que no lee no deja parado al demonio.
    t = Terminal(daemon, can)
    t.open()
    t.write("stty raw -echo; echo re''ady; exec sleep 1000\n")
    t.until("ready")
    for _ in range(40):
        t.write("x" * 40000)
    until(lambda: not t.read() or t.error, 20)
    checks("too much for who does not read", t.error and t.error["code"] == "limit", t.error)
    with daemon.connect() as d:
        checks("and the daemon goes on", d.ask("hello")["ok"])

    # Quitarlo vale al momento, también en las abiertas.
    first, second = Terminal(daemon, can), Terminal(daemon, boss)
    first.open(), second.open()
    pids = first.pid(), second.pid()
    code, _ = daemon.run("access", "revoke", "laptop", "terminal.open", "--yes")
    first.until(None)
    checks("without the permission, it is closed", code == 0 and first.error and first.error["code"] == "no_permission"
           and until(lambda: not alive(pids[0])), first.error)
    checks("only that one", alive(pids[1]))
    daemon.run("access", "allow", "laptop", "terminal.open", "--yes")
    access = os.path.join(daemon.data, "access.json")
    serial = lambda: str(json.load(open(access))["serial"])
    installer = lambda *a: subprocess.run([daemon.env["KINTSUGI_INSTALLER"], "--data", daemon.data, *a], env=daemon.env, capture_output=True, text=True)
    installer("access-terminal", serial(), "off")
    second.until(None)
    checks("turning it off closes them", second.error and second.error["code"] == "no_permission" and until(lambda: not alive(pids[1])), second.error)
    checks("and no more", Terminal(daemon, can).open()["ok"] is False)
    for words in (("on",), ("on", me, "x"), ("off", me), ("maybe",), ("on", "root")):
        checks("not " + " ".join(words), installer("access-terminal", serial(), *words).returncode != 0)
    checks("on again", installer("access-terminal", serial(), "on", me).returncode == 0)

    # El cliente de verdad.
    gateway = Gateway(daemon)
    folder = os.path.join(home, "config", "kintsugi", "remotes")
    os.makedirs(folder)
    for name, key in (("den", can), ("guest", cannot)):
        with open(os.path.join(folder, name + ".json"), "w") as f:
            json.dump({"url": gateway.url, "token": key, "ca": "", "expires": 4000000000}, f)
        os.chmod(os.path.join(folder, name + ".json"), 0o600)
    c = Client(daemon, "den")
    checks("kintsugictl remote terminal", c.until("$ "), c.text)
    c.write("stty size; echo he''llo\r")
    checks("it writes there", c.until("hello") and "30 100" in c.text, c.text)
    c.size(70, 20)
    c.write("sleep 0.3; stty size\r")
    checks("it follows the size of this one", c.until("20 70"), c.text)
    c.write("sleep 100\r")
    time.sleep(0.3)
    c.write("\x03echo aft''er\r")
    checks("Ctrl+C is for the other side", c.until("after"), c.text)
    c.write("stty -echo; cat > pasted\r")
    time.sleep(0.5)
    paste = "".join(f"line {n}\n" for n in range(9000))
    writer = threading.Thread(target=c.write, args=(paste + "\x04",))
    writer.start()
    writer.join(60)
    c.write("echo ok''ay\r")
    checks("a long paste, whole and in order", c.until("okay") and open(os.path.join(home, "pasted")).read() == paste)
    c.write("exit 5\r")
    checks("it ends with the code of the shell", c.wait() == 5)
    c = Client(daemon, "guest")
    checks("without the permission it says why", c.wait() == 255 and "has no permission to open a terminal" in c.text, c.text)
    c = Client(daemon, "nowhere")
    checks("a name that is not there", c.wait() == 255, c.text)
    c = Client(daemon, "den")
    c.until("$ ")
    gateway.peers[-1].sock.shutdown(socket.SHUT_RDWR)
    checks("a cut connection says so", c.wait() == 255 and "den: " in c.text, c.text)
    r = subprocess.run([daemon.ctl, "remote", "terminal", "den"], env=daemon.env, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    checks("only in a terminal", r.returncode == 255 and "only works in a terminal" in r.stdout + r.stderr, r)
    c = Client(daemon, "den")
    c.until("$ ")
    c.write("echo pid=$$=\r")
    pid = int(c.match(r"pid=(\d+)=")[1])
    os.kill(c.pid, 1)
    c.wait()
    checks("closing this window ends that shell", until(lambda: not alive(pid), 15))

    t = Terminal(daemon, can)
    t.open()
    pid = t.pid()
    daemon.stop()
    checks("it ends with the daemon", until(lambda: not alive(pid)))

    # El ayudante no se fía del demonio.
    h = Helper(daemon)
    raw = base64.b64decode(can)
    forged = base64.b64encode(raw.replace(b'"laptop"', b'"boss"')).decode()
    checks("helper: a key without the permission", "needs the permission" in h.ask(cannot, "5", "80", "24")[0])
    checks("helper: a forged key", all(h.ask(k, "5", "80", "24")[0][0] == "E" for k in (forged, "", "x")))
    checks("helper: what is badly written", all(h.ask(raw=x)[0][0] == "E" for x in (b"x", b"\0", b"\0" * 9, can.encode(), b"x" * 9000))
           and h.ask(can, "5", "80")[0][0] == "E" and h.ask(can, "5", "80", "0")[0][0] == "E" and h.ask(can, "5", "80", "24", "x")[0][0] == "E")
    said, fds = h.ask(can, "77", "80", "24")
    checks("helper: it gives only the terminal", said.startswith("S77 ") and said.endswith(" " + me) and len(fds) == 1, said)
    pid = int(said.split()[1])
    os.close(fds[0])
    said, _ = h.answer()
    checks("helper: and says when it ends", said.startswith(f"X{pid} ") and not alive(pid), said)
    installer("access-disable", serial(), "laptop")
    checks("helper: who was turned off", h.ask(can, "5", "80", "24")[0][0] == "E")
    installer("access-enable", serial(), "laptop")
    installer("access-terminal", serial(), "off")
    checks("helper: turning it off works at once", "are off" in h.ask(can, "5", "80", "24")[0])
    checks("helper: it ends well", h.close() == 0)
    installer("access-terminal", serial(), "on", me)
    h = Helper(daemon, me)
    checks("helper: never as the user of the daemon", "user of the daemon" in h.ask(can, "5", "80", "24")[0])
    h.close()


if __name__ == "__main__":
    main("terminal", run)
