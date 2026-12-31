#!/bin/sh
# Todo lo que compila el compilador pasa el verificador de bytecode
# (kit/vm/src/verify.c), y un .kbc estropeado o de otra versión no se ejecuta.
# uso: run.sh <kintsugictl> <test_verify> <raíz del repositorio> <kintsugiVm>
CTL=$1; CHECK=$2; ROOT=$3; VM=$4
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
n=0
for f in "$ROOT"/tests/lenguaje/*.pz "$ROOT"/tests/e2e/*.pz "$ROOT"/tests/jit/*.pz "$ROOT"/examples/language/*.pz \
         "$ROOT"/examples/stress/*.pz; do
    [ -f "$f" ] || continue
    n=$((n + 1))
    "$CTL" -i -o "$TMP/$n.kbc" "$f" > "$TMP/$n.log" 2>&1
    [ -f "$TMP/$n.kbc" ] || { echo "MAL: no compila $f"; cat "$TMP/$n.log"; exit 1; }
    echo "$n $f" >> "$TMP/names"
done
[ "$n" -ge 40 ] || { echo "MAL: solo $n programas"; exit 1; }
"$CHECK" "$TMP"/*.kbc > "$TMP/out" 2>&1 || { cat "$TMP/out" "$TMP/names"; exit 1; }
echo "ok: $n programas"

# El último byte del código es el operando de un salto o un POP: con 0xFF
# detrás, el programa acaba en un opcode que no existe.
echo 'console.log("ran");' > "$TMP/x.pz"
"$CTL" -i -o "$TMP/x.kbc" "$TMP/x.pz" > /dev/null 2>&1
cp "$TMP/x.kbc" "$TMP/version.kbc"
printf '\377' >> "$TMP/x.kbc"
out=$("$CTL" "$TMP/x.kbc" 2>&1); r=$?
echo "$out" | grep -q 'invalid bytecode at byte' && [ $r -ne 0 ] && ! echo "$out" | grep -q '^ran' ||
    { echo "MAL: un .kbc estropeado se ejecuta (código $r): $out"; exit 1; }
echo "ok: un .kbc estropeado no se ejecuta"

# La versión es el byte 4 (tras el número mágico): la anterior, la siguiente y una lejana.
for run in "$VM" "$CTL"; do
    "$run" "$TMP/version.kbc" 2>&1 | grep -q '^ran' || { echo "MAL: $run no ejecuta el .kbc sin tocar"; exit 1; }
done
now=$(od -An -tu1 -j4 -N1 "$TMP/version.kbc" | tr -d ' ')
for version in $((now - 1)) $((now + 1)) 255; do
    printf "\\$(printf %o "$version")" | dd of="$TMP/version.kbc" bs=1 seek=4 conv=notrunc 2> /dev/null
    for run in "$VM" "$CTL"; do
        out=$("$run" "$TMP/version.kbc" 2>&1); r=$?
        echo "$out" | grep -q "bytecode version $version and this Kintsugi only runs version $now; compile its .pz again" &&
            [ $r -ne 0 ] && ! echo "$out" | grep -q '^ran' ||
            { echo "MAL: $run con un .kbc de la versión $version (código $r): $out"; exit 1; }
    done
done
echo "ok: un .kbc de otra versión no se ejecuta y dice qué hacer"
