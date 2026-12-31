#!/bin/sh
# Fuzzer de procesos para ctest: prepara las semillas y llama a fuzz_proc.py.
#   kbc: compila tests/lenguaje/*.pz a .kbc con el cliente y muta esos .kbc
#        para kintsugiVm (cargador + executor).
#   pz:  muta los propios .pz para kintsugictl (compilador + VM).
# uso: run_proc.sh kbc|pz SEGUNDOS kintsugictl kintsugiVm CARPETA_PZ SALIDA
MODO="$1"; SEG="$2"; CLI="$3"; VM="$4"; PZ="$5"; OUT="$6"
DIR=$(dirname "$0")
rm -rf "$OUT"; mkdir -p "$OUT/semillas" || exit 2
if [ "$MODO" = kbc ]; then
    for f in "$PZ"/*.pz; do
        n=$(basename "$f" .pz)
        # Cada script en su carpeta: !# charget y los import son relativos a él.
        mkdir -p "$OUT/c/$n"; cp "$f" "$OUT/c/$n/"
        (cd "$OUT/c/$n" && "$CLI" -i "$n.pz" -o "$n.kbc" >/dev/null 2>&1)
        [ -s "$OUT/c/$n/$n.kbc" ] && cp "$OUT/c/$n/$n.kbc" "$OUT/semillas/"
    done
    BIN="$VM"
else
    cp "$PZ"/*.pz "$OUT/semillas/"
    BIN="$CLI"
fi
n=$(ls "$OUT/semillas" | wc -l)
[ "$n" -gt 0 ] || { echo "sin semillas en $OUT/semillas"; exit 2; }
echo "$n semillas ($MODO)"
exec python3 "$DIR/fuzz_proc.py" "$MODO" "$SEG" "$(nproc)" "$OUT/semillas" "$OUT/casos" "$BIN"
