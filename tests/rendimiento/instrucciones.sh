#!/bin/bash
# Instrucciones que ejecuta la VM con cada programa de este directorio
# (callgrind). No dependen de la batería ni de la carga del equipo: sirven
# para comparar dos builds aunque los milisegundos bailen.
#
#   tests/rendimiento/instrucciones.sh                       # out/build/release
#   tests/rendimiento/instrucciones.sh out/build/otro        # otro build
#   tests/rendimiento/instrucciones.sh out/build/a out/build/b   # los compara
#   FILTRO=arreglos tests/rendimiento/instrucciones.sh ...   # solo algunos
#
# Necesita valgrind. Cada programa tarda unas 50 veces más que sin él.
set -u
RAIZ="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$RAIZ/tests/rendimiento"
FILTRO="${FILTRO:-}"
[ $# -eq 0 ] && set -- "$RAIZ/out/build/release"
# Rutas absolutas: cada programa se ejecuta desde su propia carpeta.
builds=()
for b in "$@"; do builds+=("$(cd "$b" && pwd)") || exit 2; done
set -- "${builds[@]}"
command -v valgrind >/dev/null || { echo "Falta valgrind (sudo apt-get install valgrind)"; exit 2; }
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
export VM_LOG_LEVEL=ERROR

# instrucciones BUILD PROGRAMA -> millones (o "-" si falla)
instrucciones() {
    local build="$1" prog="$2" dir="$WORK/$(basename "$1")-$2"
    mkdir -p "$dir"
    "$build/kintsugictl" -i "$SRC/$prog.pz" -o "$dir/p.kbc" >/dev/null 2>&1 || { echo "-"; return; }
    (cd "$dir" && valgrind --tool=callgrind --callgrind-out-file="$dir/cg.out" \
        "$build/kit/vm/kintsugiVm" p.kbc >/dev/null 2>&1) || { echo "-"; return; }
    awk '/^summary:/ { printf "%.0f", $2 / 1e6 }' "$dir/cg.out"
}

programas=$(cd "$SRC" && ls *.pz | sed 's/\.pz$//' | grep -- "$FILTRO")
printf "%-14s" "programa"; for b in "$@"; do printf " %14s" "$(basename "$b")"; done
[ $# -eq 2 ] && printf " %8s" "cambio"; echo "   (millones de instrucciones)"
for prog in $programas; do
    printf "%-14s" "$prog"
    vals=()
    for b in "$@"; do v=$(instrucciones "$b" "$prog"); vals+=("$v"); printf " %14s" "$v"; done
    if [ $# -eq 2 ] && [ "${vals[0]}" != "-" ] && [ "${vals[1]}" != "-" ]; then
        awk -v a="${vals[0]}" -v b="${vals[1]}" 'BEGIN { printf " %7.0f%%", (b - a) * 100 / a }'
    fi
    echo
done
