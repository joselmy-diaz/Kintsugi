#!/bin/sh
# Límites del compilador que deben dar un error claro, no un programa que
# hace otra cosa (docs/implementation/seguridad-memoria.md, hallazgo 2).
# uso: run_limits.sh <kintsugictl> <esta carpeta>
ctl="$1"; SRC="$2"
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
cp "$SRC"/*.pz "$TMP/"; cd "$TMP" || exit 1
fallos=0
salida=$("$ctl" object_300_fields.pz 2>&1); r=$?
if echo "$salida" | grep -q "too many fields in an object literal (at most 255)" &&
   echo "$salida" | grep -q "No bytecode generated"; then
    echo "  ok   un objeto de 300 campos es un error"
else
    echo "  MAL  un objeto de 300 campos (r=$r): $salida"; fallos=$((fallos + 1))
fi
check() { if eval "$2"; then echo "  ok   $1"; else echo "  MAL  $1 (r=$r): $salida"; fallos=$((fallos + 1)); fi; }

# Anidar de más es un error que lo dice.
awk 'BEGIN { printf "console.log("; for (i = 0; i < 5000; i++) printf "("; printf "1"; for (i = 0; i < 5000; i++) printf ")"; print ");" }' > nest.pz
salida=$("$ctl" nest.pz 2>&1); r=$?
check "5000 paréntesis" '[ $r -eq 1 ] && echo "$salida" | grep -q "too much nesting"'

# Un error de ejecución: el programa sigue, pero el proceso termina con 1.
echo 'var a = [1]; console.log(a[9]); console.log("goes on");' > fails.pz
salida=$("$ctl" fails.pz 2>&1); r=$?
check "un error de ejecución termina con 1" '[ $r -eq 1 ] && echo "$salida" | grep -q "goes on"'
echo 'var a = [1]; console.log(a[9]); exit(0);' > chosen.pz
salida=$("$ctl" chosen.pz 2>&1); r=$?
check "exit(0) manda" '[ $r -eq 0 ]'
echo 'if (open_file("nope.txt") == null) console.log("handled");' > handled.pz
salida=$("$ctl" handled.pz 2>&1); r=$?
check "un null que da una función no es un error del programa" '[ $r -eq 0 ]'

# f(...muchos) con poca memoria: el resultado bueno o un error, nunca una
# llamada con parte de los argumentos. Los sanitizers no arrancan con
# ulimit -v: ahí no se prueba (sí con release).
{ echo 'var a = []; for (i in 300000) { a.push(i); }'
  printf 'console.log("result", math.max('; i=0; while [ $i -lt 39 ]; do printf '...a, '; i=$((i + 1)); done; echo '...a));'; } > memory.pz
echo 'console.log(1);' > one.pz
if (ulimit -v 200000 && "$ctl" one.pz) > /dev/null 2>&1; then
    for kb in 200000 230000 260000 290000 320000 400000; do
        salida=$( (ulimit -v $kb; "$ctl" memory.pz) 2>&1); r=$?
        check "argumentos con $kb KB" 'echo "$salida" | grep -q "result 299999" || { [ $r -ne 0 ] && echo "$salida" | grep -q "not enough memory"; }'
    done
else
    echo "  --   memoria limitada: no con sanitizers"
fi
exit $fallos
