#!/usr/bin/env python3
"""Fuzzer del protocolo del demonio (caja negra por el socket).

uso: fuzz_daemon.py SEGUNDOS DIR_TRABAJO kintsugid kintsugictl kintsugi-installer

Arranca el demonio con --test-permissions yes (todo concedido, para llegar a
todas las órdenes), instala un módulo y un script, y manda órdenes mutadas
desde 6 conexiones. La segunda mitad del tiempo lo arranca con
--gateway-user (este usuario hace de pasarela) y las conexiones empiezan con
`remote TOKEN` (bueno, cambiado o basura), mientras access.json cambia. Cada vez que ASan/UBSan avisa o el demonio se cae, guarda
las últimas 200 líneas en DIR_TRABAJO/hallazgos y lo vuelve a arrancar.
Sale con 1 si hubo algún hallazgo (docs/implementation/seguridad-memoria.md).
"""
import os, random, re, socket, subprocess, sys, threading, time

segundos, T, DEMONIO, CLI, INST = float(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5]
os.makedirs(T, exist_ok=True)
SOCK = os.path.join(T, "data", "kintsugi.sock")
env = dict(os.environ, KINTSUGI_DATA=os.path.join(T, "data"), KINTSUGI_SOCKET=SOCK, KINTSUGI_INSTALLER=INST,
           ASAN_OPTIONS="abort_on_error=0", NO_COLOR="1")
hallazgos = os.path.join(T, "hallazgos"); os.makedirs(hallazgos, exist_ok=True)
recientes, lock = [], threading.Lock()
stats = {"lineas": 0, "reinicios": 0, "hallazgos": 0}

pasarela = False
TOKENS = []

def arrancar():
    log = open(os.path.join(T, "daemon.err"), "ab")
    extra = ["--gateway-user", str(os.getuid())] if pasarela else []
    p = subprocess.Popen([DEMONIO, "--data", os.path.join(T, "data"), "--test-permissions", "yes"] + extra,
                         env=env, stdout=log, stderr=log)
    for _ in range(600):
        if os.path.exists(SOCK):
            try:
                s = socket.socket(socket.AF_UNIX); s.settimeout(60); s.connect(SOCK)
                s.sendall(b"hello\n"); s.recv(4096); s.close(); return p
            except OSError:
                pass
        time.sleep(0.1)
    return p

open(os.path.join(T, "store.pz"), "w").write(
    '!# module\n!# export items, add\n!# import "daemon"\n!# permission scripts.control "*"\nvar items = [];\nfunction add(x) { items.push(x); '
    'return [items.length, daemon.caller(), daemon.allowed("scripts.control", "worker")]; }\n')
open(os.path.join(T, "worker.pz"), "w").write('while (true) { await wait(0.5); }\n')

NOMBRES = ["store", "worker", "nope", "a" * 300, "../etc", "*", "-x", "", "STORE", "store\x00x", "é"]
CLAVES = ["home.light", "tmp.1", "a" * 5000, "x..y", ".", "*", "home.*", "a.b.c.d.e.f.g", "\xff\xfe"]
JSONS = ['[1,2,3]', '{"a":1}', '"x"', '[' * 100 + ']' * 100, '[' * 5000, '{"a":' * 70 + '1' + '}' * 70,
         '1e999', '-0', '"\\ud800"', '"\\u0000"', '[' + ','.join(['"' + 'x' * 100 + '"'] * 2000) + ']',
         '{"' + 'k' * 70000 + '":1}', '9' * 400, 'nul', '[1,]', '{"a"}', '"\\', '\x00', '[1e309,-1e309]']
PERMISOS = ["state.read", "state.write", "state.delete", "scripts.view", "scripts.control", "modules.use",
            "memory.read", "memory.write", "state", "state.leer", "x" * 300, "*", ""]

def token_remoto():
    import base64
    t = random.choice(TOKENS) if TOKENS else "x"
    c = random.randrange(6)
    if c == 0: return t
    if c == 1:
        b = bytearray(base64.b64decode(t)); i = random.randrange(len(b)); b[i] ^= 1 << random.randrange(8)
        return base64.b64encode(bytes(b)).decode()
    if c == 2: return t[:random.randrange(len(t) + 1)]
    if c == 3: return base64.b64encode(os.urandom(random.choice([0, 1, 64, 3000, 20000]))).decode()
    if c == 4:
        b = base64.b64decode(t).replace(b"\ned25519:", random.choice([b"\n", b"\ned25519:\n", b"ed25519:", b"\nrsa:"]))
        return base64.b64encode(b).decode()
    return random.choice(["", "=", "====", "%%%", "A" * 70000, t + "\x00", t + " " + t])

def emparejar():
    x = lambda: random.choice(["0" * 64, "a" * 64, "A" * 64, "f" * 63, "", "g" * 64, "0" * 5000])
    if random.random() < 0.7: return f"pair {x()} {x()} {x()}"
    codigo = random.choice(["2345-6789-ABCD-EFGH", "23456789abcdefgh", "2" * 15, "1" * 16, "-" * 300, "2" * 5000])
    return f"pair-open {codigo} {random.choice(['1', '600', '601', '-1', 'x', '9' * 40])} {token_remoto()}"

def orden():
    c = random.randrange(30)
    if c == 29: return random.choice(["people", "audit", "audit " + random.choice(["-1", "0", "7", "x", "9" * 40])])
    if c == 28: return emparejar()
    if c == 27: return "remote " + token_remoto()
    n, k, j = random.choice(NOMBRES), random.choice(CLAVES), random.choice(JSONS)
    num = random.choice(["0", "-1", "999999999999999999999", "1e9", "nan", "0x10", "3", "", "-9223372036854775808"])
    if c == 0: return "hello"
    if c == 1: return "status"
    if c == 2: return f"logs {n} {num}"
    if c == 3: return f"read {k}"
    if c == 4: return f"write {k} {j}"
    if c == 5: return f"delete {k}"
    if c == 6: return f"wait {k} {num} {random.choice(['0', '0.01', '-5', '1e9'])}"
    if c == 7: return "request " + " ".join(f"{random.choice(PERMISOS)} {random.choice(CLAVES + ['-'])}" for _ in range(random.choice([1, 2, 70])))
    if c == 8: return f"module_get {n} {random.choice(['items', 'secret', 'x' * 400])}"
    if c == 9: return f"module_call {n} {random.choice(['add', 'items', 'nope'])} {j}"
    if c == 10: return "modules"
    if c == 11: return f"{random.choice(['stop', 'start', 'reload'])} {n}"
    if c == 12: return "permissions"
    if c == 13: return f"run {n}"
    if c == 14: return random.choice(["stat", "Hello", "reads " + k, "writ " + k + " " + j, "module"])
    if c == 15: return " ".join(["write"] + ["x"] * random.choice([129, 130, 131, 500]))
    if c == 16: return "\t".join(["module_call", n, "add", j])
    if c == 17: return random.choice(["follow " + n, "follow"])
    if c == 18: return "x" * random.choice([255, 256, 257, 4096, 70000])
    if c == 19: return "stop" + " " * random.choice([240, 250, 251, 252, 300]) + n
    if c == 21: return "delegate" + random.choice(["", " x", " " + "a" * 300])
    if c == 22:
        pase = random.choice(["0" * 64, "a" * 63, "f" * 65, "", "-", "g" * 64, "0" * 64 + "\x00"])
        return f"inherit {pase} " + " ".join(f"{random.choice(PERMISOS)} {random.choice(CLAVES + NOMBRES + ['-'])}"
                                             for _ in range(random.choice([0, 1, 2, 70])))
    if c == 24: return random.choice(["memory", "memory " + n])
    if c == 25: return f"memory_get {n} {random.choice(['', 'items', 'secret', 'x' * 400, '$props0'])}"
    if c == 26: return f"memory_set {n} {random.choice(['items', 'secret', 'nope', 'x' * 70])} {j}"
    if c == 20: return bytes(random.randrange(256) for _ in range(random.randint(1, 300))).decode("latin1")
    return f"write {k} " + ("[" + "1," * random.choice([10, 100000, 400000]) + "1]")

def cambiar_accesos(bueno, intento):
    """access.json cambia con las conexiones abiertas: bueno, apagado o roto (nunca a medias, como el instalador)."""
    ruta = os.path.join(T, "data", "access.json")
    texto = [bueno, bueno.replace(b'"enabled":true', b'"enabled":false'), mutar(bueno), bueno[:len(bueno) // 2]][intento % 4]
    with open(ruta + ".new", "wb") as f: f.write(texto)
    os.rename(ruta + ".new", ruta)

def mutar(linea):
    b = bytearray(linea.encode("utf-8", "surrogateescape") if isinstance(linea, str) else linea)
    for _ in range(random.choice([0, 0, 1, 2])):
        if not b: break
        i = random.randrange(len(b))
        op = random.randrange(4)
        if op == 0: b[i] = random.randrange(256)
        elif op == 1: del b[i:i + random.randint(1, 8)]
        elif op == 2: b[i:i] = random.choice([b"\x00", b"\r", b" ", b"\t", b"\"", b"\\", b"%s%n", b"\xff"])
        else: b[i:i] = b[i:i + 50] * random.randint(1, 20)
    return bytes(b)

def cliente(n, fin):
    while time.time() < fin:
        try:
            s = socket.socket(socket.AF_UNIX); s.settimeout(2); s.connect(SOCK)
        except OSError:
            time.sleep(0.2); continue
        try:
            if pasarela and random.random() < 0.9:
                s.sendall(mutar(emparejar() if random.random() < 0.2 else "remote " + token_remoto()) + b"\n")
            for _ in range(random.randint(1, 40)):
                linea = mutar(orden())
                with lock:
                    recientes.append(linea); del recientes[:-200]
                    stats["lineas"] += 1
                fin_linea = b"" if random.random() < 0.03 else b"\n"
                s.sendall(linea + fin_linea)
                if random.random() < 0.5:
                    try: s.recv(1 << 20)
                    except OSError: pass
            if random.random() < 0.2:
                s.shutdown(socket.SHUT_WR)
        except OSError:
            pass
        finally:
            s.close()

p = arrancar()
for f in ("store.pz", "worker.pz"):
    subprocess.run([CLI, "install", os.path.join(T, f), "--yes"], env=env, cwd=T, capture_output=True, timeout=120)
for nombre, permisos in (("web", ["state.read home.*", "state.write home.*", "modules.use store"]),
                         ("short", ["state.read *"])):
    args = [CLI, "remote", "add", nombre, "--yes", "--expires", "1y" if nombre == "web" else "20"]
    for x in permisos: args += ["--allow", x]
    out = subprocess.run(args, env=env, cwd=T, capture_output=True, text=True, timeout=120).stdout
    TOKENS += [l for l in out.split() if re.fullmatch(r"[A-Za-z0-9+/]{60,}=*", l)]
if not TOKENS:   # sin ellos no se prueba nada de lo remoto
    p.terminate()
    sys.exit("no remote token could be created:\n" + out)
inicio = time.time()
fin = inicio + segundos
hilos = [threading.Thread(target=cliente, args=(i, fin), daemon=True) for i in range(6)]
for h in hilos: h.start()
visto = vuelta = 0
ruta_acceso = os.path.join(T, "data", "access.json")
ACCESO = open(ruta_acceso, "rb").read() if os.path.exists(ruta_acceso) else b""
while time.time() < fin:
    if not pasarela and time.time() > inicio + segundos / 2:
        # Segunda mitad: con conexiones remotas.
        pasarela = True
        p.terminate()
        try: p.wait(timeout=30)
        except subprocess.TimeoutExpired: p.kill(); p.wait()
        p = arrancar()
        continue
    if pasarela and ACCESO:
        vuelta += 1
        cambiar_accesos(ACCESO, vuelta)
    time.sleep(0.5)
    err = open(os.path.join(T, "daemon.err"), "rb").read()
    nuevo = err[visto:]
    caido = p.poll() is not None
    if b"AddressSanitizer" in nuevo or b"runtime error:" in nuevo or caido:
        stats["hallazgos"] += 1
        k = stats["hallazgos"]
        with lock:
            open(os.path.join(hallazgos, f"caso{k}.lineas"), "wb").write(b"\n----\n".join(recientes))
        open(os.path.join(hallazgos, f"caso{k}.txt"), "wb").write(
            (b"CAIDO rc=%d\n" % p.returncode if caido else b"") + nuevo[-8000:])
        print(f"HALLAZGO {k}: caido={caido}", flush=True)
        visto = len(err)
        if caido:
            stats["reinicios"] += 1
            p = arrancar()
    visto = max(visto, len(err) - 100000)
for h in hilos: h.join(timeout=5)
p.terminate(); p.wait(timeout=20)
stats["tokens"] = len(TOKENS)
print(stats)
if stats["hallazgos"]:
    print("hallazgos en", hallazgos)
    sys.exit(1)
