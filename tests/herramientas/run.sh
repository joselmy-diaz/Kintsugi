#!/bin/sh
# kintsugictl check y test (ctl/dev.pz, lib/test.pz).
# uso: run.sh <kintsugictl>
CTL=$1
export NO_COLOR=1
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
cd "$TMP" || exit 1
fails=0
check() { if eval "$2"; then echo "  ok   $1"; else echo "  MAL  $1 (código $r): $out"; fails=$((fails + 1)); fi; }
has() { echo "$out" | grep -qF -- "$1"; }

mkdir sub out
printf '!# export add\nfunction add(a, b) { return a + b; }\n' > sum.pz
printf '!# import "test" in t\n!# import "../sum.pz" in s\nt.test("adds", () => { t.equal(s.add(1, 2), 3); t.near(0.1 + 0.2, 0.3); t.not_equal(1, "1"); t.ok([]); });\n' > sub/good_test.pz
printf 'let = ;\n' > out/skipped_test.pz
out=$("$CTL" test 2>&1); r=$?
check "test: todo pasa y salta out/" '[ $r -eq 0 ] && has "sub/good_test.pz" && has "1 file, 0 failed"'
check "test no deja archivos" '[ -f sub/good_test.pz ] && [ "$(ls -A sub | wc -l)" -eq 1 ]'
out=$("$CTL" check --strict 2>&1); r=$?
check "check: sin errores" '[ $r -eq 0 ] && has "2 files, 0 with errors, 0 warnings"'

printf '!# import "test" in t\nt.test("bad", () => { t.equal([1], [2], "list"); });\nt.test("next", () => { t.ok(1); });\n' > a_test.pz
printf 'var x = null;\nx.split(",");\n' > b_test.pz
printf 'function f() { exit(3); }\nfunction g() { return [1, f()]; }\ng();\n' > c_test.pz
printf 'while (true) { }\n' > d_test.pz
out=$("$CTL" test --timeout 2 a_test.pz b_test.pz c_test.pz d_test.pz sub 2>&1); r=$?
check "test: sale con 1" '[ $r -eq 1 ] && has "5 files, 4 failed"'
check "test: dice qué esperaba y sigue" 'has "list: expected [2], got [1]" && has "ok   next" && has "a_test.pz: 1 failed"'
check "test: error de la VM" 'has "b_test.pz: errors while running"'
check "test: código de salida (exit dentro de dos funciones)" 'has "c_test.pz: exit code 3" && ! has "runtime error"'
check "test: plazo" 'has "d_test.pz: more than 2 s"'

printf 'console.log(conut);\n' > warn.pz
out=$("$CTL" check warn.pz sum.pz 2>&1); r=$?
check "check: un aviso no es un error" '[ $r -eq 0 ] && has "2 files, 0 with errors, 1 warning"'
out=$("$CTL" check --strict warn.pz 2>&1); r=$?
check "check --strict: sí lo es" '[ $r -eq 1 ]'
printf 'let = ;\n' > broken.pz
out=$("$CTL" check 2>&1); r=$?
check "check: error de sintaxis" '[ $r -eq 1 ] && has "broken.pz:1:" && has "1 with errors"'
out=$("$CTL" check nope 2>&1); r=$?
check "una ruta que no existe" '[ $r -eq 1 ] && has "nope does not exist" && ! has "runtime error"'
exit $fails
