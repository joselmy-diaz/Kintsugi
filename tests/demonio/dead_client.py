# Un cliente que cierra mientras espera una respuesta no pone al demonio a
# girar (su socket queda siempre listo para leer), y el que solo cierra su
# lado de escritura recibe la suya.
# Uso: dead_client.py SOCKET PID_DEL_DEMONIO
import os
import socket
import sys
import time

path, pid = sys.argv[1:3]


def cpu():
    fields = open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def waiting(seconds):
    """Una conexión que espera una clave que nadie va a cambiar."""
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(20)
    s.connect(path)
    s.sendall(b"request state.read nobody.*\n")
    assert b'"ok":true' in s.recv(4096)
    s.sendall(b"wait nobody.key 0 %d\n" % seconds)
    return s


time.sleep(0.5)
start = cpu()
time.sleep(2)
idle = cpu() - start
dead = waiting(4)
time.sleep(0.3)
dead.close()
start = cpu()
time.sleep(2)
used = cpu() - start
print(f"idle {idle:.2f} s, with a dead client {used:.2f} s of CPU in 2 s")
half = waiting(1)
half.shutdown(socket.SHUT_WR)
answer = half.recv(4096)
print("half-closed:", answer)
# Girando gasta casi los 2 s; quieto, casi nada (algo más con ASan o TSan).
sys.exit(0 if used < idle + 0.7 and b'"ok":true' in answer else 1)
