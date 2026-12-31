"""Emparejar con un código (kintsugictl remote pair, pair-open y pair) y el usuario
de la pasarela en gateway.conf.

Las pruebas (HMAC) se calculan aquí por su cuenta. El kintsugid de la prueba es
two_users.c: ve a este proceso como otro usuario mientras se llama "fake-gateway".

uso: pairing.py kintsugictl kintsugid kintsugi-installer kintsugid_two_users
"""
import contextlib, getpass, hashlib, hmac, json, os, re, secrets, socket, time
from harness import main, until

REFUSED = '{"version":1,"ok":false,"code":"pair","error":"the code is wrong, was already used or expired"}'
LETTERS = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"
FP = hashlib.sha256(b"the certificate").hexdigest()
SECRETS = set()   # lo que no puede salir en ningún registro


def new_code():
    code = "".join(secrets.choice(LETTERS) for _ in range(16))
    SECRETS.update((code, "-".join(code[i:i + 4] for i in range(0, 16, 4))))
    return code


def mac(code, side, *parts):
    text = "\n".join((f"kintsugi-pair-1 {side}", *parts))
    proof = hmac.new(code.replace("-", "").encode(), text.encode(), hashlib.sha256).hexdigest()
    SECRETS.add(proof)
    return proof


@contextlib.contextmanager
def as_gateway():
    def name(text):
        with open("/proc/self/comm", "w") as f:
            f.write(text)
    with open("/proc/self/comm") as f:
        before = f.read().strip()
    name("fake-gateway")
    try:
        yield
    finally:
        name(before)


def logs(daemon):
    """Todo lo que ha escrito: su registro y su salida."""
    with open(os.path.join(daemon.data, "daemon.log"), errors="replace") as f:
        return f.read() + daemon.log()


def send(daemon, *words):
    """Lo que hace la pasarela: (la respuesta tal cual, si el demonio cerró después)."""
    with as_gateway(), daemon.connect() as c:
        c.send(" ".join(words))
        return c.line(), c.line() is None


def pair(daemon, code, fp=FP, seen=FP):
    """Como un cliente que vio el certificado `seen` y una pasarela con el `fp`."""
    nonce = secrets.token_hex(32)
    line, closed = send(daemon, "pair", fp, nonce, mac(code, "client", seen, nonce))
    return line, closed, nonce


def refused(daemon, code, **how):
    line, closed, _ = pair(daemon, code, **how)
    return line == REFUSED and closed


def token(daemon, name, expires="30d"):
    code, out = daemon.run("remote", "add", name, "--allow", "state.read home.*", "--expires", expires, "--yes")
    found = re.search(r"^([A-Za-z0-9+/=]{100,})$", out, re.M)
    if code or not found:
        raise RuntimeError(f"remote add {name}: {code}\n{out}")
    SECRETS.add(found[1])
    return found[1]


def open_code(daemon, tok, seconds=600):
    code = new_code()
    with daemon.connect() as c:
        answer = c.ask(f"pair-open {code} {seconds} {tok}")
    if not answer["ok"]:
        raise RuntimeError(f"pair-open: {answer}")
    return code


def with_the_command(daemon, checks):
    code, out = daemon.run("remote", "pair", "laptop", "--allow", "state.read home.*", "--expires", "90d", "--yes")
    shown = re.search(r"^  ((?:[2-9A-HJ-NP-Z]{4}-){3}[2-9A-HJ-NP-Z]{4})$", out, re.M)
    if not checks("remote pair shows a code", code == 0 and shown, out):
        return
    SECRETS.update((shown[1], shown[1].replace("-", "")))
    checks("and what to run on the other computer", "  kintsugictl remote connect " in out, out)
    checks("but not the token", not re.search(r"[A-Za-z0-9+/=]{100,}", out), out)
    line, closed, nonce = pair(daemon, shown[1])
    r = json.loads(line)
    tok = r.get("token", "")
    SECRETS.add(tok)
    with open(os.path.join(daemon.data, "remote", "laptop.json")) as f:
        saved = json.load(f)
    proof = mac(shown[1], "server", FP, nonce, tok)
    host = re.sub("[^a-z0-9_-]", "-", socket.gethostname().split(".")[0].lower())
    wanted = f'{{"version":1,"ok":true,"pair":"laptop","token":"{tok}","proof":"{proof}","expires":{saved["expires"]},"computer":"{host}"}}'
    checks("the right code gives the token, with the proof of the daemon", tok and line == wanted, f"{line}\n{wanted}")
    checks("the connection closes: it is not a remote connection", closed)
    with as_gateway(), daemon.connect() as c:
        c.send("remote " + tok)
        line = c.line()
    checks("the token works", '"ok":true,"remote":"laptop"' in line, line)
    checks("the code works only once", refused(daemon, shown[1]))


def codes(daemon, checks):
    tok = token(daemon, "phone")
    code = open_code(daemon, tok)
    checks("a wrong code is refused", refused(daemon, new_code()))
    checks("another certificate in the middle is refused", refused(daemon, code, seen="0" * 64))
    checks("and one that the gateway does not have", refused(daemon, code, fp="f" * 64))
    nonce = secrets.token_hex(32)
    line, _ = send(daemon, "pair", FP, secrets.token_hex(32), mac(code, "client", FP, nonce))
    checks("a proof is only for its nonce", line == REFUSED, line)
    checks("after four wrong tries the right code still works", json.loads(pair(daemon, code)[0])["ok"])

    other = token(daemon, "tablet")
    first, second = open_code(daemon, tok), open_code(daemon, other)
    for _ in range(5):
        refused(daemon, new_code())
    checks("five wrong tries cancel every open code", refused(daemon, first) and refused(daemon, second))

    code = open_code(daemon, tok)
    good = [FP, "0" * 64, mac(code, "client", FP, "0" * 64)]
    bad = [["pair"], ["pair", *good[:2]], ["pair", *good, "more"], ["pair", good[0].upper(), *good[1:]],
           ["pair", good[0], good[1][:-1], good[2]], ["pair", *good[:2], good[2] + "0"], ["pair", *good[:2], "x" * 64]]
    checks("what is badly written has the same answer", all(send(daemon, *b) == (REFUSED, True) for b in bad))
    checks("and is not a try", json.loads(send(daemon, "pair", *good)[0])["ok"])
    checks("not even the same proof works again", send(daemon, "pair", *good)[0] == REFUSED)

    old = open_code(daemon, tok)
    code = open_code(daemon, tok)
    checks("another code of the same name takes its place", refused(daemon, old) and json.loads(pair(daemon, code)[0])["ok"])

    code = open_code(daemon, tok)
    with daemon.connect() as c:
        r = c.ask(f"pair {FP} {'0' * 64} {mac(code, 'client', FP, '0' * 64)}")
    checks("only the gateway can use a code", r["code"] == "denied", str(r))
    with as_gateway(), daemon.connect() as c:
        r = c.ask(f"pair-open {new_code()} 60 {tok}")
    checks("the gateway cannot open one", r["code"] == "remote", str(r))
    with as_gateway(), daemon.connect() as c:
        c.ask(f"remote {tok}")
        r = c.ask(f"pair-open {new_code()} 60 {tok}")
    checks("a remote connection cannot open one", r == {"version": 1, "ok": False, "code": "remote",
                                                        "error": "not available to remote connections"}, str(r))
    checks("the code was still good", json.loads(pair(daemon, code)[0])["ok"])


def expiry(daemon, checks):
    tok = token(daemon, "phone")
    code = open_code(daemon, tok, 1)
    # Sin preguntar: tiene que soltarlo el demonio.
    checks("a code expires by itself", until(lambda: 'The pairing code of "phone" expired' in logs(daemon)))
    checks("an expired code is refused", refused(daemon, code))
    code = open_code(daemon, tok)
    os.remove(os.path.join(daemon.data, "remote", "phone.json"))
    checks("a code whose token was removed is refused", refused(daemon, code))
    tok = token(daemon, "brief", "3")
    try:
        code = open_code(daemon, tok)
    except RuntimeError as e:   # tan lento que el token ya caducó
        checks("a code whose token expired is refused", "expired" in str(e), str(e))
    else:
        time.sleep(3.2)
        checks("a code whose token expired is refused", refused(daemon, code))
    tok = token(daemon, "phone")
    code = open_code(daemon, tok)
    daemon.stop()
    start(daemon)
    checks("a code does not outlive the daemon", refused(daemon, code))


def failures(daemon, checks):
    """remote pair no deja un token cuando no puede dar su código."""
    names = [f"n{i}" for i in range(8)]
    tokens = [token(daemon, n) for n in names]
    for t in tokens:
        open_code(daemon, t)
    code, out = daemon.run("remote", "pair", "ninth", "--allow", "state.read home.*", "--yes")
    checks("at most eight codes are open", code == 1 and "too many pairing codes are open (at most 8)" in out, out)
    saved = lambda name: os.path.exists(os.path.join(daemon.data, "remote", name + ".json"))
    checks("and the token of the ninth is removed", not saved("ninth") and 'The token "ninth" was removed' in out, out)
    for args in (["ninth"], ["ninth", "--allow", "scripts.view"], ["--allow", "state.read x"],
                 ["ninth", "--allow", "state.read x", "--expires", "2y"], ["ninth", "--allow", "state.read x"]):
        extra = ["--yes"] if args[1:] and args[-1] != "state.read x" else []
        code, out = daemon.run("remote", "pair", *args, *extra)
        checks(f"remote pair {' '.join(args)}: nothing is created", code == 1 and not saved("ninth"), out)
    daemon.stop()
    daemon.start()
    code, out = daemon.run("remote", "pair", "ninth", "--allow", "state.read home.*", "--yes")
    checks("without a gateway it says so", code == 1 and "Set up a gateway first" in out and not saved("ninth"), out)
    daemon.stop()
    code, out = daemon.run("remote", "pair", "ninth", "--allow", "state.read home.*", "--yes")
    checks("without the daemon too", code == 2 and not saved("ninth"), f"{code} {out}")


def conf(daemon, checks):
    """gateway.conf: este usuario hace de pasarela, si el demonio le hace caso."""
    path = os.path.join(daemon.data, "gateway.conf")
    me = getpass.getuser()

    def accepted(what, text, *options, prepare=None, expected=True, notice=""):
        with contextlib.suppress(FileNotFoundError):
            os.remove(path)
        if text is not None:
            with open(path, "w") as f:
                f.write(text)
            os.chmod(path, 0o644)
        if prepare:
            prepare()
        at = len(logs(daemon))
        daemon.start("yes", *options)
        with daemon.connect() as c:
            c.ask("hello")
            is_gateway = "must start the connection with remote" in c.ask("read a").get("error", "")
        daemon.stop()
        log = logs(daemon)[at:]
        warned = "Without remote connections: " in log
        checks(f"gateway.conf: {what}", is_gateway == expected and warned == bool(notice) and notice in log, log[:1500])

    def linked():
        os.rename(path, path + ".real")
        os.symlink(path + ".real", path)

    accepted("the user it says is the gateway", f"# a comment\n\n  gateway_user = {me}  \n")
    accepted("a number is a user too", f"gateway_user={os.getuid()}\n")
    accepted("without the file, no remote connections", None, expected=False)
    accepted("one that others can write is not used", f"gateway_user = {me}\n", prepare=lambda: os.chmod(path, 0o666),
             expected=False, notice="that nobody else can write")
    accepted("nor one that the group can write", f"gateway_user = {me}\n", prepare=lambda: os.chmod(path, 0o664),
             expected=False, notice="that nobody else can write")
    accepted("nor a link", f"gateway_user = {me}\n", prepare=linked, expected=False, notice="it is a link")
    accepted("a user that does not exist", "gateway_user = no-such-user\n", expected=False, notice="unknown user")
    accepted("root is not the gateway", "gateway_user = root\n", expected=False, notice="unknown user (and not root): root")
    accepted("a line it does not know", f"gateway_user = {me}\nport = 7443\n", expected=False, notice="gateway.conf:2: expected")
    accepted("two users", f"gateway_user = {me}\ngateway_user = {me}\n", expected=False, notice="gateway.conf:2: expected")
    accepted("a value with spaces", "gateway_user = a b\n", expected=False, notice="gateway.conf:1: expected")
    accepted("without the user", "# nothing\n", expected=False, notice="it has no  gateway_user")
    accepted("--gateway-user wins", "gateway_user = no-such-user\n", "--gateway-user", me)
    accepted("--gateway-user wins (another user)", f"gateway_user = {me}\n", "--gateway-user", str(os.getuid() + 1),
             expected=False)
    os.remove(path)


def start(daemon):
    daemon.start("yes", "--gateway-user", str(os.getuid() + 1))


def run(daemon, checks, options):
    normal, daemon.kintsugid = daemon.kintsugid, options[0]
    start(daemon)
    with_the_command(daemon, checks)
    codes(daemon, checks)
    expiry(daemon, checks)
    failures(daemon, checks)
    daemon.kintsugid = normal
    conf(daemon, checks)
    log = logs(daemon)
    checks("the logs say who paired", 'Paired "laptop"' in log and "was cancelled: 5 wrong tries" in log)
    found = [s for s in SECRETS if s and s in log]
    checks("no code, proof or token is in the logs", len(SECRETS) > 30 and not found, str(found))


if __name__ == "__main__":
    main("pairing", run)
