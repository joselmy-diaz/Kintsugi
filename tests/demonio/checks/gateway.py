"""Una pasarela de mentira para probar daemon.connect: habla WebSocket (RFC 6455)
lo justo, y cada prueba decide qué contesta, también mal."""
import base64, hashlib, socket, ssl, struct, threading
from harness import PATIENCE

TEXT, BINARY, CLOSE, PING, PONG, CONTINUE = 1, 2, 8, 9, 10, 0
MAGIC = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def frame(opcode, data=b"", fin=True, masked=False, length=None):
    """Una trama; length miente sobre el largo."""
    data = data.encode() if isinstance(data, str) else data
    n = len(data) if length is None else length
    mask = 0x80 if masked else 0
    head = bytes([(0x80 if fin else 0) | opcode])
    if n < 126:
        head += bytes([mask | n])
    elif n < 65536:
        head += bytes([mask | 126]) + struct.pack(">H", n)
    else:
        head += bytes([mask | 127]) + struct.pack(">Q", n)
    return head + (b"\0\0\0\0" if masked else b"") + data   # con la máscara 0, los datos no cambian


class Peer:
    """Una conexión que llegó a la pasarela."""

    def __init__(self, sock):
        self.sock, self.data = sock, b""
        self.request = b""

    def _more(self):
        more = self.sock.recv(65536)
        if not more:
            raise ConnectionError("the client closed")
        self.data += more

    def hello(self):
        """Lee la petición HTTP."""
        while b"\r\n\r\n" not in self.data:
            self._more()
        self.request, self.data = self.data.split(b"\r\n\r\n", 1)

    def raw(self, data):
        self.sock.sendall(data.encode() if isinstance(data, str) else data)

    def accept(self, key=None):
        """Acepta el WebSocket (con key, contesta a otra clave)."""
        self.hello()
        if key is None:
            key = next(l.split(b":", 1)[1].strip() for l in self.request.split(b"\r\n")
                       if l.lower().startswith(b"sec-websocket-key:")).decode()
        answer = base64.b64encode(hashlib.sha1((key + MAGIC).encode()).digest()).decode()
        self.raw("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 f"Sec-WebSocket-Accept: {answer}\r\n\r\n")

    def _take(self, n):
        while len(self.data) < n:
            self._more()
        taken, self.data = self.data[:n], self.data[n:]
        return taken

    def frame(self):
        """(opcode, datos) de la siguiente trama del cliente, que va enmascarada."""
        first, second = self._take(2)
        n = second & 127
        if n == 126:
            n = struct.unpack(">H", self._take(2))[0]
        elif n == 127:
            n = struct.unpack(">Q", self._take(8))[0]
        if not second & 0x80:
            raise ValueError("a client frame without mask")
        mask = self._take(4)
        return first & 15, bytes(b ^ mask[i & 3] for i, b in enumerate(self._take(n)))

    def text(self):
        """El siguiente mensaje de texto; ConnectionError si el cliente se va."""
        while True:
            opcode, data = self.frame()
            if opcode == TEXT:
                return data.decode()
            if opcode == CLOSE:
                raise ConnectionError("the client closed")

    def say(self, text):
        self.raw(frame(TEXT, text))


class Gateway:
    """Escucha en un puerto libre de 127.0.0.1. handler(peer, n) atiende la
    conexión número n (desde 0) y, al volver, se cierra."""

    def __init__(self, handler, certificate=None):
        self.handler, self.errors, self.count = handler, [], 0
        self.context = None
        if certificate:
            self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            self.context.load_cert_chain(certificate)
        self.server = socket.create_server(("127.0.0.1", 0))
        self.port = self.server.getsockname()[1]
        self.url = f"{'wss' if certificate else 'ws'}://127.0.0.1:{self.port}/"
        threading.Thread(target=self._listen, daemon=True).start()

    def _listen(self):
        while True:
            try:
                sock, _ = self.server.accept()
            except OSError:
                return
            n, self.count = self.count, self.count + 1
            threading.Thread(target=self._serve, args=(sock, n), daemon=True).start()

    def _serve(self, sock, n):
        sock.settimeout(PATIENCE)
        try:
            if self.context:
                sock = self.context.wrap_socket(sock, server_side=True)
            self.handler(Peer(sock), n)
        except (OSError, ssl.SSLError):
            pass   # el cliente se fue: es lo normal al terminar
        except Exception as e:
            self.errors.append(repr(e))
        finally:
            sock.close()

    def close(self):
        # shutdown despierta al accept() del otro hilo; close() solo, no.
        self.server.shutdown(socket.SHUT_RDWR)
        self.server.close()
