#!/bin/bash
# Fase 13: de punta a punta. El ctl compila un .pz y lo ejecuta; después la VM
# ejecuta sola el .kbc generado. Las dos salidas deben coincidir con esperado.txt.
# uso: run_e2e.sh <kintsugictl> <kintsugiVm> <dir-de-este-script>
set -u
ctl="$1"; VM="$2"; SRC="$3"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cp "$SRC/programa.pz" "$SRC/datos.json" "$WORK/"
cd "$WORK" || exit 1
export VM_LOG_LEVEL=WARN

# Solo las líneas del programa: sin colores ANSI ni mensajes del ctl.
limpiar() { sed 's/\x1b\[[0-9;]*m//g' | grep -vE '^\s*$|^(=|🚀|✅|📦|   |  ✓|Stack)'; }

timeout 60 "$ctl" -o main.kbc programa.pz > ctl.out 2>ctl.err
rc=$?
if [ $rc -ne 0 ]; then echo "ctl terminó con $rc"; cat ctl.err; exit 1; fi
[ -s main.kbc ] || { echo "el ctl no generó main.kbc"; exit 1; }
limpiar < ctl.out > ctl.txt
diff -u "$SRC/esperado.txt" ctl.txt || { echo "salida del ctl distinta"; exit 1; }

timeout 60 "$VM" main.kbc > vm.out 2>vm.err
rc=$?
if [ $rc -ne 0 ]; then echo "la VM terminó con $rc"; cat vm.err; exit 1; fi
limpiar < vm.out > vm.txt
diff -u "$SRC/esperado.txt" vm.txt || { echo "salida de la VM distinta"; exit 1; }

if grep -q "ERROR" ctl.err vm.err; then echo "errores en el log:"; grep ERROR ctl.err vm.err; exit 1; fi
echo "e2e OK"
