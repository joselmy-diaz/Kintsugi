#!/bin/sh
# kintsugictl init --plugin: crea un plugin que se compila con el SDK, pasa su
# prueba y se instala; no sobrescribe y rechaza nombres que no valen.
# uso: new_plugin.sh <kintsugictl> <carpeta de compilación de Kintsugi> <cmake> <compilador de C>
set -u
CTL=$1; KINTSUGI=$2; CMAKE=$3; CC=$4
unset KINTSUGI_PLUGIN_PATH
TMP=$(mktemp -d "${TMPDIR:-/tmp}/kintsugi-new-plugin.XXXXXX"); trap 'rm -rf "$TMP"' EXIT
cd "$TMP" || exit 1
fails=0
check() { if eval "$2"; then echo "  ok   $1"; else echo "  MAL  $1"; sed 's/^/       /' out; fails=$((fails + 1)); fi; }

"$CTL" init --plugin hello > out 2>&1; r=$?
check "it creates the plugin" '[ $r -eq 0 ] && [ -f hello/src/hello.c ] && [ -f hello/hello.plugin ] && ! grep -rq "{{" hello'
"$CTL" init --plugin hello > out 2>&1; r=$?
check "it never overwrites" '[ $r -ne 0 ] && grep -q "nothing was created" out'
for name in Bad 1x a-b ../x ""; do
    "$CTL" init --plugin "$name" > out 2>&1; r=$?
    check "not a valid name: '$name'" '[ $r -ne 0 ] && [ "$(ls)" = "$(printf "hello\nout")" ]'
done
"$CTL" init --plugin other "a folder" > out 2>&1; r=$?
check "in another folder" '[ $r -eq 0 ] && [ -f "a folder/other.plugin" ]'

"$CMAKE" -S hello -B build -DKintsugi_DIR="$KINTSUGI" -DCMAKE_C_COMPILER="$CC" > out 2>&1 && "$CMAKE" --build build >> out 2>&1; r=$?
check "it builds with the SDK, without warnings" '[ $r -eq 0 ] && ! grep -q "warning:" out && [ -f build/plugins/hello.plugin ]'
KINTSUGI_PLUGIN_PATH="$TMP/build/plugins" "$CTL" test hello/tests > out 2>&1; r=$?
check "its test passes" '[ $r -eq 0 ] && grep -q "1 file, 0 failed" out'
DESTDIR="$TMP/root" "$CMAKE" --install build > out 2>&1; r=$?
check "it installs next to the other plugins" '[ $r -eq 0 ] && [ -f "$TMP/root$KINTSUGI/plugins/libhello.so" ]'
[ $fails -eq 0 ] || exit 1
