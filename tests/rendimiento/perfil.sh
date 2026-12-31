#!/bin/bash
# Perfil por opcode de los programas de este directorio (fase 0 del JIT,
# docs/implementation/jit.md). Necesita la compilación de perfil:
#
#   cmake --preset profile && cmake --build --preset profile
#   tests/rendimiento/perfil.sh               # todos
#   tests/rendimiento/perfil.sh recursion     # solo los que contienen "recursion"
#
# Para cada programa: instrucciones ejecutadas, ciclos de CPU, qué parte se
# va en los handlers y qué parte en el despacho (dispatch_done + leer el
# opcode), y los opcodes que más ciclos gastan. Los tiempos absolutos no
# valen poco (el perfil frena algo el programa): mirar las proporciones.
set -u
RAIZ="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$RAIZ/tests/rendimiento"
FILTRO="${1:-}"
TOP="${KINTSUGI_PROFILE_TOP:-8}"
BUILD="${KINTSUGI_BUILD:-$RAIZ/out/build/profile}"
ctl="$BUILD/kintsugictl"
VM="$BUILD/kit/vm/kintsugiVm"
for bin in "$ctl" "$VM"; do
    if [ ! -x "$bin" ]; then
        echo "No existe $bin"
        echo "Compila primero: cmake --preset profile && cmake --build --preset profile"
        exit 2
    fi
done
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
export VM_LOG_LEVEL=ERROR

for pz in "$SRC"/*.pz; do
    nombre="$(basename "$pz" .pz)"
    [ -n "$FILTRO" ] && [[ "$nombre" != *"$FILTRO"* ]] && continue
    dir="$WORK/$nombre"; mkdir -p "$dir"; cp "$pz" "$dir/"
    cd "$dir" || exit 2
    # El cliente compila main.kbc (su perfil se descarta); se perfila la VM sola.
    KINTSUGI_PROFILE_OUT=/dev/null "$ctl" -o main.kbc "$nombre.pz" > /dev/null 2>&1
    KINTSUGI_PROFILE_OUT="$dir/perfil.txt" "$VM" main.kbc > /dev/null 2>&1
    echo "== $nombre"
    head -n $((TOP + 2)) "$dir/perfil.txt"
    echo
done
