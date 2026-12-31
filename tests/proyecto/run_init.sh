#!/bin/bash
# kintsugictl init: crea la estructura base, no sobrescribe, y lo que crea
# funciona. examples/project/ debe ser exactamente `init project --module`.
# uso: run_init.sh <kintsugictl> <carpeta examples/project>
set -u
ctl="$1"; PLANTILLA="$2"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cd "$WORK"
fallos=0
comprobar() {   # descripción, orden
    if eval "$2" > /dev/null 2>&1; then echo "  ok   $1"; else echo "  MAL  $1"; fallos=$((fallos + 1)); fi
}
limpio() {      # sin errores ni avisos en la salida de un .pz
    out="$("$ctl" "$1" 2>&1)" && ! printf '%s' "$out" | grep -qE '❌|Warning|ERROR'
}

"$ctl" init project --module > init.out 2>&1; r=$?
comprobar "init con --module termina bien" '[ $r -eq 0 ] && grep -q "Created the project project" init.out'
comprobar "crea lo mismo que examples/project" 'diff -r project "$PLANTILLA"'
diff -r project "$PLANTILLA" | head -20

"$ctl" init project > again.out 2>&1; r=$?
comprobar "no sobrescribe un proyecto" '[ $r -ne 0 ] && grep -q "nothing was created" again.out && diff -r project "$PLANTILLA"'

mkdir simple && echo "mío" > simple/notes.txt
(cd simple && "$ctl" init > ../simple.out 2>&1); r=$?
comprobar "sin carpeta usa la actual y respeta lo que hay" '[ $r -eq 0 ] && [ -f simple/main.pz ] && [ "$(cat simple/notes.txt)" = "mío" ]'
comprobar "sin --module no crea modules/" '[ ! -e simple/modules ] && ! grep -q "modules/" simple/README.md'
comprobar "el título es el nombre de la carpeta" 'grep -q "\"title\": \"simple\"" simple/data/config.json'
comprobar "main.pz, sin ningún complemento" 'limpio simple/main.pz && "$ctl" simple/main.pz -- 2 | grep -qF "[x] 2." && "$ctl" simple/main.pz | grep -qF "0 of 3 done"'
comprobar "su herramienta de terminal" 'limpio simple/tools/list_data.pz && "$ctl" simple/tools/list_data.pz 2>&1 | grep -q "title: simple"'

touch archivo
"$ctl" init archivo > file.out 2>&1; r=$?
comprobar "no vale sobre un archivo" '[ $r -ne 0 ] && grep -q "is not a folder" file.out'
"$ctl" init otro --nada > opt.out 2>&1; r=$?
comprobar "una opción desconocida es un error" '[ $r -ne 0 ] && [ ! -e otro ]'
"$ctl" init "con espacio" > space.out 2>&1; r=$?
comprobar "una carpeta con espacios" '[ $r -eq 0 ] && grep -q "cd \"con espacio\"" space.out && grep -q "\"title\": \"con espacio\"" "con espacio/data/config.json"'

[ $fallos -eq 0 ] && echo "init: todo bien" || echo "init: $fallos comprobaciones fallaron"
exit $fallos
