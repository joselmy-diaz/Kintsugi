#!/bin/sh
# La shell interactiva (kintsugictl sin archivos) con la entrada de
# entrada.txt: valores de las expresiones, funciones y variables que siguen
# de una línea a otra, bloques de varias líneas, errores que no la cortan y
# órdenes (.vars). Compara con salida.esperado.
# uso: run_shell.sh <kintsugictl> <dir-de-este-script>
set -u
ctl=$1; SRC=$2
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cd "$TMP" || exit 1
timeout 30 "$ctl" < "$SRC/entrada.txt" 2>&1 | sed 's/\x1b\[[0-9;]*m//g' > salida.txt
if ! diff -u "$SRC/salida.esperado" salida.txt; then exit 1; fi
if [ -e main.kbc ]; then echo "la shell no debe escribir main.kbc"; exit 1; fi
echo "Todo bien."
