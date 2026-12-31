#!/bin/sh
# Avisos del compilador por nombres que no existen (con sugerencia).
# uso: run.sh <kintsugictl> <esta carpeta>
set -u
CTL=$1; SRC=$2
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
fails=0
check() { if eval "$2"; then printf '  ok   %s\n' "$1"; else printf '  MAL  %s\n' "$1"; fails=$((fails + 1)); fi; }
out=$("$CTL" -i -o "$TMP/t.kbc" "$SRC/typo.pz" 2>&1); r=$?
check "compila igual (solo avisa)" '[ $r -eq 0 ] && [ -f "$TMP/t.kbc" ]'
check "sugiere open_file" 'echo "$out" | grep -q "typo.pz:4: '"'"'open_fle'"'"' is not defined: did you mean '"'"'open_file'"'"'?"'
check "sugiere una variable del programa" 'echo "$out" | grep -q "typo.pz:5: '"'"'txto'"'"' is not defined: did you mean '"'"'texto'"'"'?"'
check "charget define su variable" '! echo "$out" | grep -q "'"'"'config'"'"' is not defined"'
check "en orden de línea" '[ "$(echo "$out" | grep -o "typo.pz:[0-9]*" | head -1)" = "typo.pz:4" ]'

out=$("$CTL" -i -o "$TMP/h.kbc" "$SRC/hints.pz" 2>&1); r=$?
check "hints.pz compila" '[ $r -eq 0 ]'
check "una prop mal escrita" 'echo "$out" | grep -q "hints.pz:10: <Task> has no prop '"'"'tsk'"'"': did you mean '"'"'task'"'"'?"'
check "una función cambia la variable de fuera (compartida): sin aviso" '! echo "$out" | grep -q "belongs to the outer function"'
check "un nombre corto no sugiere otro cualquiera" 'echo "$out" | grep "hints.pz:11: '"'"'foo'"'"' is not defined" | grep -vq "did you mean"'
out=$("$CTL" -i -o "$TMP/c.kbc" "$SRC/const.pz" 2>&1); r=$?
check "const no se puede cambiar" '[ $r -ne 0 ] && echo "$out" | grep -q "const.pz:3: .*inner"'
out=$("$CTL" -i -o "$TMP/y.kbc" "$SRC/try.pz" 2>&1); r=$?
check "try sin catch dice cómo se escribe" '[ $r -ne 0 ] && echo "$out" | grep -qi "try.pz:3: .*try { ... } catch"'

# Una directiva que no existe no se salta: ni en el programa, ni en lo que importa o incluye.
cd "$TMP" || exit 1
unknown() {   # unknown QUÉ TEXTO: no compila, y lo dice
    out=$("$CTL" -i -o u.kbc "$2" 2>&1); r=$?
    check "$1" '[ $r -ne 0 ] && [ ! -e u.kbc ] && echo "$out" | grep -q "'"$3"'"'
}
for word in aplicacion permiso modulo exportar conectar application defines; do
    printf '!# %s x\nconsole.log(1);\n' $word > d.pz
    unknown "!# $word no compila" d.pz "d.pz:1: unknown directive: !# $word"
done
printf 'console.log(1);\n!# aplicacion\n' > part.pz
printf '!# import "./part.pz" in p\n' > d.pz;  unknown "en un archivo importado" d.pz "part.pz:2: unknown directive"
printf '!# include "./part.pz"\n' > d.pz;      unknown "en uno incluido" d.pz "part.pz:2: unknown directive"
printf '!# app\n!# name "x"\n' > d.pz;        unknown "una de project.pz" d.pz "goes in the project.pz"
printf '!# app // comment\n!# define A 1\n!# export f\nfunction f() {}\n' > d.pz
"$CTL" -i -o ok.kbc d.pz > /dev/null 2>&1; r=$?
check "las que existen, sí" '[ $r -eq 0 ] && [ -f ok.kbc ]'

# charget lee JSON de verdad: lo que no lo es dice la línea y qué sobra.
printf '!# charget "./data.json" in data\nconsole.log(to_json(data));\n' > j.pz
charget() {   # charget TEXTO SALIDA
    printf "$1" > data.json
    out=$("$CTL" j.pz 2>&1); expected=$2
    check "charget: $2" 'echo "$out" | grep -qF -- "$expected"'
}
charget '{"a": [-1, 1.5e2], "b": "\\u00e1"}' '{"a":[-1,150],"b":"á"}'
charget '\357\273\277{"a": 1}' '{"a":1}'
charget '{\n  "a": 1,\n}' "line 3: extra comma before '}'"
charget '[1,\n2,]' "line 2: extra comma before ']'"
charget '{\n  // note\n  "a": 1}' 'line 2: JSON has no comments'
charget '{\n  # note\n  "a": 1}' 'line 2: JSON has no comments'
charget '{"a": "\\q"}' 'line 1: unknown escape'
charget '{"a": "\\q#"}' 'line 1: unknown escape'

# Un error sin catch dice desde dónde se llamó; un throw sin catch acaba.
out="$(cd "$SRC" && "$CTL" trace.pz 2>&1)"; r=$?
check "el error de la VM lleva su camino y el programa sigue" '[ $r -eq 1 ] && echo "$out" | grep -q "trace.pz:2 (in read)" && echo "$out" | grep -q "called from trace.pz:4 (in middle)" && echo "$out" | grep -q "goes on"'
check "un throw sin catch acaba el programa" 'echo "$out" | grep -q "trace.pz:8 (in fail): uncaught error: own error" && ! echo "$out" | grep -q never'
out=$("$CTL" -i -o "$TMP/k.kbc" "$SRC/case.pz" 2>&1); r=$?
check "case fuera de un switch lo dice" '[ $r -ne 0 ] && echo "$out" | grep -q "case.pz:1: .*only works inside switch"'
exit $fails
