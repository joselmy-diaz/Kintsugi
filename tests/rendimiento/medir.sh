#!/bin/bash
# Prueba de velocidad: ejecuta cada programa de este directorio y mide cuánto
# tarda. Compila con release para que los números signifiquen algo:
#
#   cmake --preset release && cmake --build --preset release
#   tests/rendimiento/medir.sh                    # 5 repeticiones
#   tests/rendimiento/medir.sh 10                 # 10 repeticiones
#   tests/rendimiento/medir.sh 5 recursion        # solo los que contienen "recursion"
#
# Columnas (mediana de las repeticiones, en milisegundos):
#   cliente  kintsugictl programa.pz: compilar + ejecutar
#   vm       kintsugiVm main.kbc: solo ejecutar el bytecode ya compilado
#   python   el mismo programa en Python (programa.py), como referencia
#
# Cada programa imprime un resultado que se compara con su .esperado: si
# alguno da otro resultado, la prueba falla (una optimización no debe romper
# nada). Variables: KINTSUGI_BUILD (por defecto out/build/release).
set -u
RAIZ="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$RAIZ/tests/rendimiento"
REPS="${1:-5}"
FILTRO="${2:-}"
BUILD="${KINTSUGI_BUILD:-$RAIZ/out/build/release}"
ctl="${KINTSUGI_CLI:-$BUILD/kintsugictl}"
VM="${KINTSUGI_VM:-$BUILD/kit/vm/kintsugiVm}"

for bin in "$ctl" "$VM"; do
    if [ ! -x "$bin" ]; then
        echo "No existe $bin"
        echo "Compila primero: cmake --preset release && cmake --build --preset release"
        exit 2
    fi
done
case "$BUILD" in *asan*|*tsan*) echo "⚠️  Build con sanitizers: los tiempos serán varias veces más lentos";; esac
PY="$(command -v python3 || true)"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
export VM_LOG_LEVEL=ERROR

# Solo las líneas del programa (sin colores ni mensajes de la VM).
limpiar() { sed 's/\x1b\[[0-9;]*m//g' | grep -vE '^\s*$|^(=|🚀|✅|📦|  ✓|Stack|   )'; }

ahora() { date +%s%N; }

# mediana de los números (ms) que llegan por la entrada
mediana() { sort -n | awk '{a[NR]=$1} END {if (NR==0) print "-"; else if (NR%2) print a[(NR+1)/2]; else print int((a[NR/2]+a[NR/2+1])/2)}'; }

# medir <repeticiones> <comando...>: imprime el tiempo de cada ejecución en ms
medir() {
    local n="$1"; shift
    for _ in $(seq "$n"); do
        local t0; t0=$(ahora)
        "$@" > /dev/null 2>&1
        echo $(( ($(ahora) - t0) / 1000000 ))
    done
}

printf "\nKintsugi: %s\n%d repeticiones, mediana en ms\n\n" "$BUILD" "$REPS"
printf "%-12s %9s %9s %9s %12s   %s\n" "programa" "cliente" "vm" "python" "vm/python" "resultado"
printf "%-12s %9s %9s %9s %12s   %s\n" "--------" "-------" "--" "------" "---------" "---------"

fallos=0
total_vm=0
for pz in "$SRC"/*.pz; do
    nombre="$(basename "$pz" .pz)"
    [ -n "$FILTRO" ] && [[ "$nombre" != *"$FILTRO"* ]] && continue
    dir="$WORK/$nombre"; mkdir -p "$dir"; cp "$pz" "$dir/"
    cd "$dir" || exit 2

    # Una ejecución para comprobar el resultado y generar main.kbc
    timeout 300 "$ctl" -o main.kbc "$nombre.pz" 2>&1 | limpiar > salida.txt
    if diff -q "$SRC/$nombre.esperado" salida.txt > /dev/null; then
        resultado="ok"
    else
        resultado="FALLO: $(tr '\n' ' ' < salida.txt) (esperado: $(tr '\n' ' ' < "$SRC/$nombre.esperado"))"
        fallos=$((fallos + 1))
    fi

    cliente=$(medir "$REPS" "$ctl" "$nombre.pz" | mediana)
    vm=$(medir "$REPS" "$VM" main.kbc | mediana)
    python="-"; relacion="-"
    if [ -n "$PY" ] && [ -f "$SRC/$nombre.py" ]; then
        python=$(medir "$REPS" "$PY" "$SRC/$nombre.py" | mediana)
        relacion=$(awk -v a="$vm" -v b="$python" 'BEGIN { if (b > 0) printf "%.1fx", a / b; else print "-" }')
    fi
    total_vm=$((total_vm + vm))
    printf "%-12s %9s %9s %9s %12s   %s\n" "$nombre" "$cliente" "$vm" "$python" "$relacion" "$resultado"
done

printf "\nTotal vm: %d ms\n" "$total_vm"
printf "vm/python: 2.0x = la VM tarda el doble que Python; 0.5x = la mitad.\n"
exit $fallos
