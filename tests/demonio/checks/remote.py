"""daemon.connect: usar el demonio de otra máquina por su pasarela.

Dos partes: con una pasarela de mentira que contesta cualquier cosa (rechazos,
cortes, respuestas mal formadas) y con una que pasa las órdenes a un demonio
de verdad.

uso: remote.py kintsugictl kintsugid kintsugi-installer
"""
import json, os, re, shutil, ssl, subprocess, sys, threading
from concurrent.futures import ThreadPoolExecutor
from gateway import BINARY, CLOSE, CONTINUE, PING, PONG, TEXT, Gateway, frame
from harness import SCRIPTS, Connection, main, until

TOKEN = "QSB0b2tlbg=="
WELCOME = '{"version":1,"ok":true,"remote":"phone","expires":4000000000,"permissions":[]}'
CLIENT = os.path.join(SCRIPTS, "client.pz")


def value(v):
    return json.dumps({"version": 1, "ok": True, "exists": True, "value": v, "key_version": 1})


def answering(answer):
    """Una pasarela buena; answer(peer, orden, n) contesta cada orden de la conexión n."""
    def handler(peer, n):
        peer.accept()
        assert peer.text() == TOKEN
        peer.say(WELCOME)
        while True:
            answer(peer, peer.text(), n)
    return handler


def once(bad):
    """La primera conexión contesta con bad(peer) a la primera orden y se corta; las demás, bien."""
    def answer(peer, order, n):
        if n > 0:
            return peer.say(value("fine"))
        bad(peer)
        raise ConnectionError
    return answering(answer)


def http(text):
    def handler(peer, n):
        peer.hello()
        peer.raw(text)
    return handler


def refusing(text):
    def handler(peer, n):
        peer.accept()
        peer.text()
        peer.say(text)
        peer.text()
    return handler


def slowly(peer, data):
    """De byte en byte."""
    for b in data:
        peer.raw(bytes([b]))


def fake_cases():
    """(qué, pasarela, operaciones tras connect, lo que tiene que salir, lo que no)"""
    no = "connect => false"
    refused = [
        ("the daemon refuses the token", refusing('{"ok":false,"code":"revoked","error":"the token \\"x\\" was removed"}'),
         'daemon.connect: the token "x" was removed'),
        ("a refusal without a message", refusing('{"ok":false}'), "the daemon refused the token"),
        ("an answer to the token that is not JSON", refusing("what?"), "the daemon refused the token"),
        ("HTTP 403", http("HTTP/1.1 403 Forbidden\r\n\r\n"), "the gateway refused the connection (HTTP 403: is it started with --origin?)"),
        ("HTTP 404", http("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"), "the gateway answered HTTP 404 (wrong path?)"),
        ("something that is not HTTP", http("220 mail.example ESMTP\r\n\r\n"), "is not a Kintsugi gateway (bad WebSocket answer)"),
        ("headers without end", http("HTTP/1.1 101 X\r\nA: " + "a" * 40000), "is not a Kintsugi gateway (bad WebSocket answer)"),
        ("the answer to another key", lambda peer, n: peer.accept("b3RoZXI="), "is not a Kintsugi gateway (bad WebSocket answer)"),
        ("closed before answering", lambda peer, n: peer.hello(), "the gateway closed the connection (is it a Kintsugi gateway?)"),
        ("closed after the token", lambda peer, n: (peer.accept(), peer.text()), "the gateway closed the connection"),
    ]
    for what, handler, message in refused:
        yield what, handler, ["read:home.a"], [no, message, "read => null"], []

    # A mitad: esa orden da null con su motivo, y la siguiente abre otra conexión.
    cut = "the gateway closed the connection"
    broken = "the gateway broke the WebSocket protocol"
    for what, bad, message in [
        ("cut without an answer", lambda p: None, cut),
        ("cut in the middle of a frame", lambda p: p.raw(frame(TEXT, value(1))[:20]), cut),
        ("cut in the middle of a message", lambda p: p.raw(frame(TEXT, '{"ok":', fin=False)), cut),
        ("a close with its reason", lambda p: p.raw(frame(CLOSE, b"\x03\xe9going\naway")), cut + ": going away"),
        ("a close without a reason", lambda p: p.raw(frame(CLOSE)), cut),
        ("a masked frame", lambda p: p.raw(frame(TEXT, value(1), masked=True)), broken),
        ("an unknown opcode", lambda p: p.raw(frame(3, b"x")), broken),
        ("a continuation of nothing", lambda p: p.raw(frame(CONTINUE, value(1))), broken),
        ("a message inside another", lambda p: p.raw(frame(TEXT, "a", fin=False) + frame(TEXT, "b")), broken),
        ("a long ping", lambda p: p.raw(frame(PING, b"x" * 126)), broken),
        ("a binary message", lambda p: p.raw(frame(BINARY, value(1))), "the gateway sent a binary message"),
        ("text that is not UTF-8", lambda p: p.raw(frame(TEXT, b'"\xff\xfe"')), "a message that is not text"),
        ("a zero byte", lambda p: p.raw(frame(TEXT, b'{"ok":true}\0')), "a message that is not text"),
        ("a huge length", lambda p: p.raw(frame(TEXT, b"{", length=1 << 40)), "the daemon's answer is too long"),
        ("a length of 64 bits with sign", lambda p: p.raw(frame(TEXT, b"{", length=(1 << 64) - 1)), broken),
    ]:
        yield what, once(bad), ["read:home.a", "read:home.a"], \
            ["connect => true", "read => null", message, 'read => "fine"'], []

    # Lo que no es la respuesta esperada pero no rompe la conexión.
    def odd(text):
        return answering(lambda peer, order, n: peer.say(text if order == "read home.a" else value("same")))
    for what, text, message in [
        ("an answer that is not JSON", "{nope", "the remote daemon sent something that is not JSON"),
        ("an answer that is not an object", "[1]", "the remote daemon sent something that is not JSON"),
        ("an empty answer", "", "the remote daemon sent something that is not JSON"),
        ("an answer without ok", "{}", "daemon.read: daemon error"),
        ("an error of the daemon", '{"ok":false,"code":"key","error":"bad key"}', "daemon.read: bad key"),
        ("ok without a value", '{"ok":true}', "read => null"),
    ]:
        yield what, odd(text), ["read:home.a", "read:home.b", "connected"], \
            ["connect => true", "read => null", message, 'read => "same"', "connected => true"], []

    def ping(peer, order, n):
        peer.raw(frame(PING, b"are you there") + frame(PONG))
        assert peer.frame() == (PONG, b"are you there")
        peer.say(value("after a ping"))

    def pieces(peer, order, n):
        text = value("ñandú in pieces").encode()
        peer.raw(frame(TEXT, text[:5], fin=False) + frame(PING) + frame(CONTINUE, text[5:60], fin=False) + frame(CONTINUE, text[60:]))
        assert peer.frame()[0] == PONG

    for what, answer, text in [
        ("a ping in the middle is answered", ping, "after a ping"),
        ("a message in pieces", pieces, "ñandú in pieces"),
        ("an answer byte by byte", lambda p, o, n: slowly(p, frame(TEXT, value("slow"))), "slow"),
        ("a big answer", lambda p, o, n: p.say(value("b" * 70000)), "b" * 70000),
    ]:
        yield what, answering(answer), ["read:home.a", "read:home.a"], \
            ["connect => true", f'read => {json.dumps(text, ensure_ascii=False)}'], ["read => null"]

    def silent(peer, order, n):
        if order.startswith("read"):
            peer.say(value(1))
    yield "a wait that nobody answers ends", answering(silent), ["wait:home.a|0", "read:home.a"], \
        ["daemon.wait: the gateway did not answer in time", "wait => null", "read => 1"], []


def fake(daemon, checks):
    cases = [(Gateway(c[1]), *c) for c in fake_cases()]

    # Cuatro procesos a la vez, cada uno con varias pasarelas: arrancar es lo lento.
    def client(some):
        ops = [op for gateway, _, _, ops, _, _ in some for op in ("mark", f"connect:{gateway.url}|{TOKEN}", *ops)]
        out = daemon.run(CLIENT, "--", *ops)[1]
        return re.sub(r"\x1b\[[0-9;]*m", "", out).split("mark => \"?\"\n")
    with ThreadPoolExecutor(4) as pool:
        parts = [cases[i::4] for i in range(4)]
        for some, outs in zip(parts, pool.map(client, parts)):
            for (gateway, what, _, _, wanted, unwanted), out in zip(some, outs[1:]):
                wrong = [w for w in wanted if w not in out] + [f"not {u}" for u in unwanted if u in out]
                checks(what, not wrong and not gateway.errors, f"{wrong} {gateway.errors}\n{out[:1500]}")
                gateway.close()
            checks("a client goes through all of its gateways", len(outs) == len(some) + 1 and clean("".join(outs)), outs[-1][-3000:])


def clean(out):
    return "Sanitizer" not in out and "runtime error:" not in out


def addresses(daemon, checks):
    """Direcciones y tokens que no valen: ni se conecta."""
    must = "the address must start with wss:// (or ws:// on this machine)"
    invalid = "invalid address:"
    cases = [("http://127.0.0.1/", TOKEN, must), ("", TOKEN, must), ("ws://example.com/", TOKEN, "ws:// only works with this machine"),
             ("ws://127.example.com/", TOKEN, "ws:// only works with this machine"),
             ("ws://127.0.0.1:0/", TOKEN, invalid), ("ws://127.0.0.1:70000/", TOKEN, invalid), ("ws://127.0.0.1:x/", TOKEN, invalid),
             ("ws:///", TOKEN, invalid), ("ws://[::1/", TOKEN, invalid), ("ws://[x]/", TOKEN, invalid), ("ws://127.0.0.1/a b", TOKEN, invalid),
             ("ws://127.0.0.1@example.com/", TOKEN, invalid), ("ws://127.0.0.1:1/", "not base64!", "the remote token is not valid"),
             ("ws://127.0.0.1:1/", "", "no remote token")]
    out = daemon.run(CLIENT, "--", *[f"connect:{url}|{token}" for url, token, _ in cases])[1]
    answers = re.split(r"connect => ", out)
    for (url, token, message), text, result in zip(cases, answers, answers[1:]):
        checks(f"not valid: {url or 'nothing'} {token if token != TOKEN else ''}",
               message in text and result.startswith("false"), text[-600:])


def certificates(daemon, checks):
    path = os.path.join(daemon.work, "cert.pem")
    # La clave y el certificado en el mismo archivo; solo vale para 127.0.0.1.
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                    "-subj", "/CN=test", "-addext", "subjectAltName=IP:127.0.0.1", "-days", "2", "-keyout", path,
                    "-out", path + ".crt"], check=True, capture_output=True)
    with open(path, "a") as f, open(path + ".crt") as crt:
        f.write(crt.read())
    gateway = Gateway(answering(lambda peer, order, n: peer.say(value("secret"))), path)
    trust = {"KINTSUGI_REMOTE_CA": path + ".crt"}
    def client(url, env):
        return daemon.run(CLIENT, "--", f"connect:{url}|{TOKEN}", "read:home.a", env=env)[1]
    out = client(gateway.url, trust)
    checks("wss:// with its certificate", 'read => "secret"' in out, out)
    out = client(gateway.url, None)
    checks("a certificate nobody trusts", "connect => false" in out and "is not trusted" in out, out)
    out = client(gateway.url.replace("127.0.0.1", "localhost"), trust)
    checks("a certificate of another name", "connect => false" in out and "is not trusted" in out, out)
    out = client(gateway.url, {"KINTSUGI_REMOTE_CA": "/nope.pem"})
    checks("a certificate that is not there", "cannot read the certificate in KINTSUGI_REMOTE_CA" in out, out)
    checks("the token never went to a server that is not trusted", not gateway.errors, str(gateway.errors))
    gateway.close()
    old = Gateway(answering(lambda peer, order, n: peer.say(value("secret"))), path)
    old.context.maximum_version = ssl.TLSVersion.TLSv1_2
    out = client(old.url, trust)
    checks("a gateway with only TLS 1.2", "connect => false" in out and "does not support TLS 1.3" in out, out)
    old.close()
    # TLS 1.3, pero con un acuerdo de claves de solo curva elíptica.
    old = Gateway(answering(lambda peer, order, n: peer.say(value("secret"))), path)
    old.context.set_ecdh_curve("prime256v1")
    out = client(old.url, trust)
    checks("a gateway without ML-KEM", "connect => false" in out and "does not support TLS 1.3" in out, out)
    old.close()
    plain = Gateway(lambda peer, n: (peer.raw("HTTP/1.1 400 Bad Request\r\n\r\n"), peer.hello()))
    out = client(plain.url.replace("ws:", "wss:"), trust)
    checks("wss:// to something without TLS", "is it a wss:// gateway?" in out and "connect => false" in out, out)
    plain.close()


class Relay:
    """Como kintsugi-gateway: cada WebSocket es una conexión con el demonio."""

    def __init__(self, daemon):
        self.daemon, self.waiting = daemon, threading.Semaphore(0)
        self.gateway = Gateway(self.serve)

    def serve(self, peer, n):
        peer.accept()
        token = peer.text()
        with Connection(self.daemon.socket) as d:
            d.send("remote " + token)
            while (line := d.line()) is not None:
                peer.say(line)
                order = peer.text()
                d.send(order)
                if order.startswith("wait "):
                    self.waiting.release()


def real(daemon, checks):
    """Con un demonio de verdad detrás."""
    daemon.start()
    daemon.install("store")
    code, out = daemon.run("daemon", "remote", "add", "phone", "--allow", "state.read home.*", "--allow", "state.write home.*",
                           "--allow", "state.delete home.*", "--allow", "modules.use store", "--yes")
    token = re.search(r"^\s*([A-Za-z0-9+/=]{100,})\s*$", out, re.M)[1]
    daemon.stop()
    daemon.start("no", "--gateway-user", str(os.getuid()))
    relay = Relay(daemon)
    url = relay.gateway.url
    # El demonio «de esta máquina» del cliente no existe: todo va por la pasarela.
    alone = {"KINTSUGI_SOCKET": os.path.join(daemon.work, "none.sock")}
    connect = f"connect:{url}|{token}"

    def remote():
        d = Connection(daemon.socket)
        d.ask("remote " + token)
        return d

    with remote() as d:
        until(lambda: d.ask("modules")["modules"][0]["state"] == "serving")
    code, out = daemon.run(CLIENT, "--", connect, "connected", "info", "namespace", 'write:home.a|{"on":true}', "read:home.a", "delete:home.a", "read:home.a",
                           "read:other.a", "modules", "get", 'set:"far"', "get", "wait:home.a|0", "close", "connected", "read:home.a", env=alone)
    text = re.sub(r"\x1b\[[0-9;]*m", "", out)
    got = [l for l in text.split("\n") if " => " in l and not l.startswith("info")]
    checks("everything by the gateway", code == 0 and got == [
        "connect => true", "connected => true", "namespace => null", "write => true", 'read => {"on":true}', "delete => true",
        "read => null", "read => null", 'modules => ["store"]', 'get => "new"', 'set => "far"', 'get => "far"', "wait => null",
        "close => null", "connected => false", "read => null"], text)
    checks("info", re.search(r'info => \{.*"name":"phone"', text) and url in text and '"scope":"home.*"' in text, text)
    checks("what the token does not allow", 'the remote token "phone" has no permission to read "other.a"' in text, text)
    code, out = daemon.run(CLIENT, "--", "read:home.x", 'write:home.x|7', "read:home.x",
                           env=dict(alone, KINTSUGI_REMOTE=url, KINTSUGI_REMOTE_TOKEN=token))
    checks("KINTSUGI_REMOTE without touching the script", "read => 7" in out, out)
    out = daemon.run(CLIENT, "--", "read:home.x", env=dict(alone, KINTSUGI_REMOTE=url))[1]
    checks("KINTSUGI_REMOTE without a token", "no remote token" in out and "read => null" in out, out)
    code, out = daemon.run("remote", "check", url, env=dict(alone, KINTSUGI_REMOTE_TOKEN=token))
    checks("kintsugictl remote check", code == 0 and "phone" in out, out)
    code, out = daemon.run("remote", "check", url, env=dict(alone, KINTSUGI_REMOTE_TOKEN=TOKEN))
    checks("remote check with a bad token", code == 1 and "no signature" in out, out)

    def waiting(*ops):
        """Un cliente en daemon.wait: vuelve cuando su espera ya llegó a la pasarela."""
        while relay.waiting.acquire(blocking=False):
            pass
        p = daemon.popen(CLIENT, "--", connect, *ops, env=alone)
        if not relay.waiting.acquire(timeout=60):
            p.kill()
            raise RuntimeError("the wait did not reach the gateway:\n" + p.communicate()[0])
        return p

    p = waiting("wait:home.w|200", "read:home.w")
    with remote() as d:
        d.ask('write home.w "arrived"')
    out = p.communicate(timeout=60)[0]
    checks("wait: the change arrives", 'wait => "arrived"' in out and 'read => "arrived"' in out, out)

    p = waiting("wait:home.w|200", "read:home.w")
    os.rename(os.path.join(daemon.data, "remote", "phone.json"), os.path.join(daemon.work, "phone.json"))
    out = p.communicate(timeout=60)[0]
    checks("wait: the token is removed", "daemon.wait: the remote token was removed or replaced" in out
           and "wait => null" in out and "read => null" in out, out)
    os.rename(os.path.join(daemon.work, "phone.json"), os.path.join(daemon.data, "remote", "phone.json"))

    p = waiting("wait:home.w|200", "read:home.w")
    daemon.kill()
    out = p.communicate(timeout=60)[0]
    checks("wait: the other daemon dies", "daemon.wait: the gateway closed the connection" in out and "wait => null" in out
           and "read => null" in out, out)
    checks("the gateway understood everything", not relay.gateway.errors, str(relay.gateway.errors))
    relay.gateway.close()


def run(daemon, checks, _):
    if not shutil.which("openssl"):
        print("skipped: there is no openssl to make certificates")
        sys.exit(77)
    fake(daemon, checks)
    addresses(daemon, checks)
    certificates(daemon, checks)
    real(daemon, checks)


if __name__ == "__main__":
    main("remote", run)
