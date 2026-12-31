# Ejecuta una orden en una terminal simulada y contesta a su pregunta [y/N].
# Uso: answer.py y|n ORDEN...
import os, pty, sys

pid, fd = pty.fork()
if pid == 0:
    os.execvp(sys.argv[2], sys.argv[2:])
out, sent = b"", False
while True:
    try:
        data = os.read(fd, 4096)
    except OSError:   # EIO: la orden terminó
        break
    if not data:
        break
    out += data
    if b"[y/N]" in out and not sent:
        os.write(fd, sys.argv[1].encode() + b"\n")
        sent = True
os.waitpid(pid, 0)
sys.stdout.write(out.decode(errors="replace"))
