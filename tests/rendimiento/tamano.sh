#!/bin/bash
# Tamaño de los binarios (docs/implementation/menos-codigo.md). Mide con
# release para que los números signifiquen algo:
#
#   cmake --preset release && cmake --build --preset release
#   tests/rendimiento/tamano.sh            # tabla de binarios
#   tests/rendimiento/tamano.sh NOMBRE     # con el plugin libNOMBRE.so y sus partes más grandes
#
# Columnas (KB):
#   archivo   lo que ocupa en disco
#   strip     sin símbolos (lo que se instala)
#   código    .text
#   fija      memoria fija (.bss + .data): la ocupa cada proceso que lo carga
#
# Variables: KINTSUGI_BUILD (por defecto out/build/release).
set -u
RAIZ="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${KINTSUGI_BUILD:-$RAIZ/out/build/release}"
case "$BUILD" in *asan*|*tsan*|*debug*) echo "⚠️  $BUILD no es release: los tamaños no sirven para comparar";; esac

BINARIOS=(
    ${1:+"plugins/lib$1.so"}
    kit/vm/libkintsugi_vm.so
    kintsugictl
    kit/vm/kintsugid
    kit/vm/kintsugiVm
    plugins/libconsole.so
    plugins/libdaemon.so
    plugins/libkffi.so
    plugins/libfs.so
    plugins/libvm.so
    plugins/libmath.so
    plugins/libmain.so
)

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

kb() { echo $(( ($1 + 512) / 1024 )); }
seccion() { size -A "$1" | awk -v s="$2" '$1 == s { print $2 }'; }

printf "%-28s %8s %8s %8s %8s\n" binario archivo strip código fija
total=0
for rel in "${BINARIOS[@]}"; do
    f="$BUILD/$rel"
    if [ ! -e "$f" ]; then
        printf "%-28s %8s\n" "$rel" "(falta)"
        continue
    fi
    real="$(readlink -f "$f")"
    cp "$real" "$WORK/b" && strip "$WORK/b"
    archivo=$(stat -c %s "$real")
    sin=$(stat -c %s "$WORK/b")
    texto=$(seccion "$real" .text)
    fija=$(( $(seccion "$real" .bss || echo 0) + $(seccion "$real" .data || echo 0) ))
    total=$((total + sin))
    printf "%-28s %8d %8d %8d %8d\n" "$rel" "$(kb "$archivo")" "$(kb "$sin")" "$(kb "${texto:-0}")" "$(kb "$fija")"
done
printf "%-28s %8s %8d\n" "total (sin símbolos)" "" "$(kb "$total")"

if [ -e "$BUILD/plugins/lib${1:-}.so" ]; then
    echo
    echo "Las 20 partes más grandes de lib$1.so (KB; b = memoria fija):"
    nm -S --size-sort -C "$BUILD/plugins/lib$1.so" | tail -20 |
        while read -r _ tam tipo nombre; do
            printf "%7d %s %.70s\n" $(( (16#$tam + 512) / 1024 )) "$tipo" "$nombre"
        done
fi
