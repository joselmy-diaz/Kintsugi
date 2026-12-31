# Manda órdenes por una sola conexión al socket del demonio e imprime cada
# respuesta. Uso: raw.py SOCKET SEGUNDOS ORDEN... (NEST:N: un arreglo de N niveles)
import re, socket, sys
s = socket.socket(socket.AF_UNIX)
s.settimeout(float(sys.argv[2]))
s.connect(sys.argv[1])
f = s.makefile("r")
for order in sys.argv[3:]:
    order = re.sub(r"NEST:(\d+)", lambda m: "[" * int(m[1]) + "]" * int(m[1]), order)
    s.sendall((order + "\n").encode())
    try:
        print(f.readline().strip(), flush=True)
    except TimeoutError:
        print("no answer", flush=True)
        sys.exit(1)
