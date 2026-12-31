#!/bin/bash
# Errores y avisos de !# import y !# connect (van a stderr, así que no sirven
# los .esperado).
# uso: run_import.sh <kintsugictl> [carpeta lib/]
set -u
ctl="$1"
LIB="${2:-}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cd "$WORK"
cat > lib.pz <<'PZ'
!# export count, items, inc
var count = 0;
var items = [1];
var secret = 42;
function inc() { count += 1; }
PZ
cat > service.pz <<'PZ'
!# module
!# export n
var n = 1;
PZ
fallos=0
# caso CÓDIGO TEXTO_ESPERADO
caso() {
    printf '%s\n' "$1" > prog.pz
    salida="$("$ctl" prog.pz 2>&1 | sed 's/\x1b\[[0-9;]*m//g')"
    if printf '%s' "$salida" | grep -qF -- "$2"; then
        echo "ok: $1"
    else
        echo "FALLO: $1"; echo "  se esperaba: $2"; echo "$salida" | sed 's/^/  /'
        fallos=$((fallos + 1))
    fi
}
# Compilar para un sitio que no tiene todos los módulos (KINTSUGI_PLACE).
export KINTSUGI_PLACE="the browser: daemon vm"
caso '!# import "fs"
console.log("x");' 'the module "fs" does not exist in the browser'
caso '!# import "vm"
console.log("runs", vm.name() != null);' 'runs'
unset KINTSUGI_PLACE
I='!# import "./lib.pz" in lib'
caso "$I
console.log(lib.secret);" 'lib.secret: ./lib.pz does not export "secret"'
caso "$I
console.log(lib.nope);" 'lib.nope: ./lib.pz does not define "nope"'
caso "$I
lib.count = 5;" 'lib.count = ...: the data of ./lib.pz only changes through its functions'
caso "$I
lib.count += 5;" 'lib.count = ...: the data of ./lib.pz only changes through its functions'
caso "$I
lib.items[0] = 5;" 'lib.items... = ...: the data of ./lib.pz only changes through its functions'
caso "$I
var lib = 1;" "'lib' is the name of the imported file ./lib.pz"
caso "$I
!# import \"./service.pz\" in lib" "'lib' already names the imported file ./lib.pz"
caso '!# import "./service.pz" in s
console.log(s.n);' 'is a daemon module (!# module), but !# import copies it'
# El !# module del archivo importado no hace módulo al programa.
caso '!# import "./service.pz" in s
console.log("n:", s.n);' 'n: 1'
# !# connect: asignar dentro de un dato del módulo también es un error (se
# compila con -i: no hace falta el demonio).
printf '!# connect "store" in g\ng.tasks[0].done = true;\n' > conn.pz
if "$ctl" -i conn.pz 2>&1 | grep -qF 'g.tasks... = ...: the data of the module "store" only changes through its functions'; then
    echo "ok: connect g.tasks[0].done = v"
else
    echo "FALLO: connect g.tasks[0].done = v no da error"; fallos=$((fallos + 1))
fi

# Módulos de Kintsugi: un nombre solo (sin .pz ni ./) es un plugin o lib/*.pz.
caso '!# import "time" in clock
console.log(clock.format_utc(1709214330, "ddd DD MMM YYYY HH:mm"));' 'Thu 29 Feb 2024 13:45'
caso '!# import "time" in clock
console.log(clock.pad(3, 3));' '003'
caso '!# import "nope" in x' 'the module "nope" is not installed'
caso '!# import "nope" in x' 'Modules: fs, ffi, vm, daemon'
caso '!# import "nope" in x' 'A file of yours: !# import "./nope.pz"'
# Con .pz o una ruta es un archivo propio, aunque se llame como un módulo.
printf '!# export n\nvar n = 5;\n' > time.pz
caso '!# import "time.pz" in mine
console.log("mine:", mine.n);' 'mine: 5'
caso '!# import "./time.pz" in mine
console.log("mine:", mine.n);' 'mine: 5'
rm time.pz
caso '!# import "../time" in x' 'did not find ../time'
# La forma de antes ya no vale.
caso '!# import "kintsugi:fs"' '!# import "kintsugi:fs": write only the name: !# import "fs"'
caso '!# import "kintsugi:time" in clock' 'write only the name: !# import "time"'
# Lo que exporta y lo que no.
caso '!# import "time" in clock
console.log(clock.DAYS);' 'clock.DAYS: time does not export "DAYS"'
# KINTSUGI_LIB: se leen de esa carpeta; una ruta relativa dentro de un módulo
# es otro módulo de la biblioteca (en su misma carpeta).
mkdir -p mylib/text
printf '!# import "util.pz" in u\n!# export shout\nfunction shout(s) { return u.up(s) + "!"; }\n' > mylib/text/loud.pz
printf '!# export up\nfunction up(s) { return s.toUpperCase(); }\n' > mylib/text/util.pz
printf '!# import "text/loud" in loud\nconsole.log(loud.shout("hi"));\n' > prog.pz
if KINTSUGI_LIB="$WORK/mylib" "$ctl" prog.pz 2>&1 | grep -qF 'HI!'; then
    echo "ok: KINTSUGI_LIB y ruta relativa dentro de la biblioteca"
else
    echo "FALLO: KINTSUGI_LIB"; KINTSUGI_LIB="$WORK/mylib" "$ctl" prog.pz 2>&1 | sed 's/^/  /'
    fallos=$((fallos + 1))
fi
# Con KINTSUGI_LIB no se usan los de dentro.
printf '!# import "time" in clock\n' > prog.pz
if KINTSUGI_LIB="$WORK/mylib" "$ctl" prog.pz 2>&1 | grep -qF 'the module "time" is not installed (library from KINTSUGI_LIB)'; then
    echo "ok: KINTSUGI_LIB reemplaza la biblioteca de dentro"
else
    echo "FALLO: KINTSUGI_LIB no reemplaza"; fallos=$((fallos + 1))
fi
# Tras ? o case, un nombre seguido de : es la variable del módulo, no una clave.
printf '!# export f\nvar BIG = 7;\nfunction f(x) { switch (x) { case BIG: return "big"; } return {BIG: x > 1 ? BIG : 0}; }\n' > ternary.pz
caso '!# import "./ternary.pz" in t
console.log(t.f(9), t.f(0), t.f(7));' '{BIG: 7} {BIG: 0} big'
caso '!# import "neural" in neural
console.log(neural.run(neural.create([2, 3, 1], {code: "2"}), [1, 1]));' '[2]'
# Plugins que hay que importar (fs, ffi, vm, daemon...).
caso 'console.log(fs.exists("/"));' 'fs.exists: the module fs is not imported'
caso 'console.log(fs.exists("/"));' 'Add at the top:  !# import "fs"'
caso 'console.log(vm.version(), fs.exists("/"));' 'vm.version: the module vm is not imported'
caso 'console.log(vm.version(), fs.exists("/"));' 'fs.exists: the module fs is not imported'
caso 'daemon.read("x");' 'Add at the top:  !# import "daemon"'
caso '!# import "demonio"' 'the module "demonio" is not installed'
caso '!# import "fs"
console.log("fs:", fs.exists("/"));' 'fs: true'
caso '!# import "fs" in files
console.log("files:", files.exists("/"), files == null);' 'files: true false'
caso '!# import "fs" in math' "'math' is already the name of a module"
caso '!# import "fs" in files
var files = 1;' "'files' is the name of the imported module fs"
# console y math no hacen falta; una variable o clave propia llamada fs, tampoco.
caso 'console.log("m:", math.floor(2.5));' 'm: 2'
caso 'var fs = [7]; console.log("own:", fs.length);' 'own: 1'
caso 'var o = {fs: 3}; console.log("key:", o.fs);' 'key: 3'
# Cada archivo importa los suyos: el import del incluido no vale para el programa.
printf '!# import "fs"\nfunction here() { return fs.exists("/"); }\n' > uses_fs.pz
caso '!# include "./uses_fs.pz"
console.log("inc:", here());' 'inc: true'
caso '!# include "./uses_fs.pz"
console.log(fs.exists("/"));' 'the module fs is not imported'
# En la shell no hace falta.
if printf 'console.log("sh:", fs.exists("/"))\n.exit\n' | "$ctl" 2>&1 | grep -qF 'sh: true'; then
    echo "ok: la shell no pide import"
else
    echo "FALLO: la shell pide import"; fallos=$((fallos + 1))
fi

# Todos los módulos de lib/ se importan sin errores ni avisos.
if [ -n "$LIB" ]; then
    while IFS= read -r modulo; do
        nombre="${modulo#$LIB/}"; nombre="${nombre%.pz}"
        modulo=; [ ! -e "$LIB/$nombre/served.pz" ] || modulo='!# module\n'   # solo para módulos (accounts)
        printf "$modulo"'!# import "%s" in m\nconsole.log("loaded");\n' "$nombre" > prog.pz
        salida="$("$ctl" prog.pz 2>&1 | sed 's/\x1b\[[0-9;]*m//g')"
        if printf '%s' "$salida" | grep -qE 'Warning|Error|ERROR|❌|⚠'; then
            echo "FALLO: $nombre"; echo "$salida" | sed 's/^/  /'; fallos=$((fallos + 1))
        elif printf '%s' "$salida" | grep -qF loaded; then
            echo "ok: $nombre se importa"
        else
            echo "FALLO: $nombre no se ejecutó"; fallos=$((fallos + 1))
        fi
    done < <(find "$LIB" -name '*.pz' | sort)
fi
exit $fallos
