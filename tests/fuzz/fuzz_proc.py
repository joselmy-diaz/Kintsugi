#!/usr/bin/env python3
"""Fuzzer de procesos: muta semillas y ejecuta un binario con ASan.

uso: fuzz_proc.py MODO SEGUNDOS HILOS DIR_SEMILLAS DIR_SALIDA BINARIO [ARGS...]
  MODO kbc: el archivo mutado se pasa como main.kbc; MODO pz: como prog.pz.
Guarda en DIR_SALIDA cada entrada que hace saltar ASan/UBSan (una por firma)
y sale con 1 si hubo alguna. Las semillas las prepara run_proc.sh.
"""
import os, random, re, shutil, subprocess, sys, tempfile, threading, time

modo, segundos, hilos, semillas_dir, salida = sys.argv[1], float(sys.argv[2]), int(sys.argv[3]), sys.argv[4], sys.argv[5]
binario = sys.argv[6:]
semillas = [open(os.path.join(semillas_dir, f), 'rb').read() for f in sorted(os.listdir(semillas_dir))]
os.makedirs(salida, exist_ok=True)
fin = time.time() + segundos
firmas, lock = {}, threading.Lock()
ejecuciones = [0]
env = dict(os.environ, ASAN_OPTIONS="abort_on_error=0:symbolize=1",
           UBSAN_OPTIONS="print_stacktrace=1", VM_LOG_LEVEL="NONE", NO_COLOR="1",
           # Sin ventanas de verdad ni el demonio del sistema.
           SDL_VIDEODRIVER="dummy", TRAMA_FRAMES="2", KINTSUGI_SOCKET="/nonexistent/kintsugi.sock")

INTERESANTES = [0, 1, 0x7f, 0x80, 0xff, 0xfe, 255, 254]
TOKENS_PZ = [b"[", b"]", b"{", b"}", b"(", b")", b"=>", b"<row>", b"</row>", b"\"", b"`", b"function f(", b"await ",
             b"!# import \"x.pz\" in x\n", b"a[999999999]", b"\\", b"/*", b"//", b"0x", b"1e309", b"...", b"<", b">",
             b"=", b"+=", b"%", b".", b"?", b":", b",", b";", b"\n", b"x".join([b""] * 1), b"9" * 40]

def mutar(d):
    d = bytearray(d)
    for _ in range(random.randint(1, 6)):
        if not d:
            d += bytes([random.randrange(256)])
        op = random.randrange(8)
        i = random.randrange(len(d))
        if op == 0:
            d[i] ^= 1 << random.randrange(8)
        elif op == 1:
            d[i] = random.choice(INTERESANTES)
        elif op == 2:   # entero de 2/4 bytes
            n = random.choice([2, 4])
            v = random.choice([0, 1, 0x7fff, 0xffff, 0x7fffffff, 0xffffffff, 0x80000000, random.getrandbits(32)])
            d[i:i + n] = v.to_bytes(4, 'little')[:n]
        elif op == 3:
            del d[i:i + random.randint(1, 16)]
        elif op == 4:
            d = d[:i]   # truncar
        elif op == 5:
            j = random.randrange(len(d)); n = random.randint(1, 32)
            d[i:i] = d[j:j + n]
        elif op == 6 and modo == "pz":
            d[i:i] = random.choice(TOKENS_PZ) * random.choice([1, 1, 2, 300])
        else:
            d[i:i] = bytes(random.randrange(256) for _ in range(random.randint(1, 8)))
    return bytes(d)

def firma(err):
    m = re.search(r"(ERROR: AddressSanitizer: [\w-]+|runtime error: [^\n]{0,80}|SUMMARY: [^\n]+)", err)
    loc = re.search(r"#[0-3] 0x[0-9a-f]+ in (\w+) [^\n]*?([\w./-]+\.c:\d+)", err)
    return ((m.group(1) if m else "?") + " @ " + (loc.group(1) + " " + loc.group(2) if loc else "?"))[:200]

def trabajar(n):
    tmp = tempfile.mkdtemp(prefix="fz")
    nombre = "main.kbc" if modo == "kbc" else "prog.pz"
    ruta = os.path.join(tmp, nombre)
    while time.time() < fin:
        datos = mutar(random.choice(semillas))
        open(ruta, 'wb').write(datos)
        try:
            r = subprocess.run(binario + [nombre], cwd=tmp, env=env, capture_output=True, timeout=10)
            err = r.stderr.decode('latin1') + r.stdout.decode('latin1')
        except subprocess.TimeoutExpired:
            err = ""
        with lock:
            ejecuciones[0] += 1
        if "Sanitizer" in err or "runtime error:" in err:
            f = firma(err)
            with lock:
                if f not in firmas:
                    firmas[f] = 1
                    k = len(firmas)
                    open(os.path.join(salida, f"caso{k}.{modo}"), 'wb').write(datos)
                    open(os.path.join(salida, f"caso{k}.txt"), 'w').write(f + "\n\n" + err[-6000:])
                    print("NUEVO:", f, flush=True)
                else:
                    firmas[f] += 1
    shutil.rmtree(tmp, ignore_errors=True)

ts = [threading.Thread(target=trabajar, args=(i,)) for i in range(hilos)]
for t in ts: t.start()
for t in ts: t.join()
print(f"ejecuciones: {ejecuciones[0]}, firmas: {len(firmas)}")
for f, n in sorted(firmas.items(), key=lambda x: -x[1]):
    print(f"  {n:6d}  {f}")
if firmas:
    print("casos en", salida)
    sys.exit(1)
