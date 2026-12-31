#!/bin/sh
# Descriptores de plugins (NOMBRE.plugin) y KINTSUGI_PLUGIN_PATH
# (kit/vm/include/plugin_info.h).
# uso: run.sh <kintsugictl> <kintsugiVm> <kintsugid> <esta carpeta> <carpeta con los libgreeter*.so> <kintsugi-installer>
set -u
CTL=$1; VM=$2; KINTSUGID=$3; SRC=$4; BUILT=$5; INSTALLER=$6
export VM_LOG_LEVEL=ERROR
unset KINTSUGI_PLUGIN_PATH KINTSUGI_USE KINTSUGI_LIB
TMP=$(mktemp -d "${TMPDIR:-/tmp}/kintsugi-plugins.XXXXXX")
PID=
trap '[ -z "$PID" ] || kill -KILL "$PID" 2>/dev/null; rm -rf "$TMP"' EXIT
cd "$TMP" || exit 1
export XDG_CONFIG_HOME="$TMP/config"   # sin los plugins que haya elegido el usuario
fails=0
ok()  { printf '  ok   %s\n' "$1"; }
bad() { printf '  MAL  %s\n' "$1"; echo "$out" | sed 's/^/       /'; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
has() { echo "$out" | grep -qF -- "$1"; }
# compile CARPETAS CÓDIGO: compila sin ejecutar; deja out y r.
compile() {
    printf '%s\n' "$2" > p.pz; rm -f p.kbc
    out=$(KINTSUGI_PLUGIN_PATH=$1 "$CTL" -i -o p.kbc p.pz 2>&1); r=$?
}
run() {
    printf '%s\n' "$2" > p.pz
    out=$(KINTSUGI_PLUGIN_PATH=$1 "$CTL" p.pz 2>&1); r=$?
}

echo "Descriptors"
compile "$SRC" '!# import "trama"
var ui = trama.version;'
check "a module of a descriptor can be imported" '[ $r -eq 0 ] && [ -f p.kbc ]'
compile "$SRC" '!# import "trama" in t
var ui = t.version;'
check "with another name" '[ $r -eq 0 ]'
compile "$SRC" 'var ui = trama.version;'
check "used without its import" '[ $r -ne 0 ] && has "p.pz:1" && has "trama.version: the module trama is not imported" && has "!# import \"trama\""'
compile "$SRC" 'function f(trama) { return trama.x; } var g = trama => trama.x; f({x: 1}); g({x: 1});'
check "a parameter with that name is not the module" '[ $r -eq 0 ]'
compile "" 'var ui = nothere.version;'
check "an unknown name is still only a warning" '[ $r -eq 0 ] && has "'"'nothere'"' is not defined"'

echo "Modules that are not installed"
compile "/no/such:$TMP" '!# import "greeter"
console.log(1);'
check "an error that says where it looked" '[ $r -ne 0 ] && [ ! -f p.kbc ] && has "p.pz:1" && has "the module \"greeter\" is not installed" && has "/no/such, $TMP, "'
compile "$SRC" '!# import "greeter"'
check "it lists the modules there are" 'has ", trama" && has "fs, ffi, vm"'

echo "Broken descriptors"
mkdir -p broken
# broken NOMBRE MOTIVO: el descriptor broken/bad.plugin (ya escrito) no se usa y se dice por qué.
broken() {
    compile "$TMP/broken" '!# import "bad"'
    check "$1" '[ $r -ne 0 ] && has "is not installed" && has "bad.plugin: '"$2"'"'
    rm -rf broken/bad.plugin
}
printf 'window yes\n' > broken/bad.plugin;                  broken "no module" 'it has no \"module\"'
printf 'module\n' > broken/bad.plugin;                      broken "module without a name" '\"module\" needs one name'
printf 'module bad ../x\n' > broken/bad.plugin;             broken "two names" '\"module\" needs one name'
printf 'module ../bad\n' > broken/bad.plugin;               broken "a name with a path" '\"module\" needs one name'
printf 'module bad\nmodule other\n' > broken/bad.plugin;    broken "two modules" 'it has more than one \"module\"'
printf 'module bad\nmarkup maybe\n' > broken/bad.plugin;    broken "markup is yes or no" '\"markup\" is yes or no'
printf 'module bad\nopens page\n' > broken/bad.plugin;      broken "an extension without its dot" '\"opens\" needs one extension'
printf 'module bad\nopens .pz\n' > broken/bad.plugin;       broken "an extension of Kintsugi" '\"opens\" needs one extension'
printf 'module bad\nby_name ../x\n' > broken/bad.plugin;    broken "a function with a path" '\"by_name\" needs one function'
printf 'module bad\nby_name f number\n' > broken/bad.plugin;  broken "or with another word" '\"by_name\" needs one function'
printf 'module bad\nwindow perhaps\n' > broken/bad.plugin;  broken "window is yes or no" '\"window\" is yes or no'
printf 'module bad\0\n' > broken/bad.plugin;                broken "binary" 'it is not a text file'
printf 'module %040d\n' 0 > broken/bad.plugin;              broken "a very long name" '\"module\" needs one name'
{ echo 'module bad'; head -c 1000000 /dev/zero | tr '\0' '#'; } > broken/bad.plugin; broken "huge" 'it is too large'
{ echo 'module bad'; for i in 1 2 3 4 5 6 7 8 9; do echo "opens .v$i"; done; } > broken/bad.plugin
broken "too many extensions" 'it has too many \"opens\"'
mkfifo broken/bad.plugin; broken "a pipe does not block" 'it is not a file'
mkdir broken/bad.plugin; broken "a folder" 'it '
printf '  module bad  # comment\r\n\r\n\tnewkey a b c\nwindow no' > broken/bad.plugin
compile "$TMP/broken" '!# import "bad"
var x = bad.y;'
check "comments, spaces, CRLF and unknown keys are fine" '[ $r -eq 0 ]'
rm broken/bad.plugin
printf 'module fs\nby_name time\n' > broken/bad.plugin
compile "$TMP/broken" '!# import "time" in clock
console.log(clock.pad(3, 3), math.floor(2.5));'
check "a descriptor cannot replace the modules of Kintsugi" '[ $r -eq 0 ]'
rm broken/bad.plugin

echo "Plugins in KINTSUGI_PLUGIN_PATH"
hello='!# import "greeter"
console.log("I am", greeter.hello());'
for d in first second global old; do
    mkdir $d && cp "$BUILT/lib$d.so" $d/libgreeter.so
    printf 'module greeter\nmarkup yes\nopens .greet\nby_name load\nby_name page text\n' > $d/greeter.plugin
done
run "$TMP/first" "$hello"
check "kintsugictl loads them" '[ $r -eq 0 ] && has "I am first"'
run "first" "$hello"
check "a relative folder" 'has "I am first"'
run "$TMP/first:$TMP/second" "$hello"
check "the first folder wins" 'has "I am first"'
run ":$TMP/second::$TMP/first:$TMP/second" "$hello"
check "in the order of the variable" 'has "I am second"'
compile "$TMP/first" "$hello"
out=$(KINTSUGI_PLUGIN_PATH="$TMP/second" "$VM" p.kbc 2>&1)
check "kintsugiVm loads them" 'has "I am second"'
run "$TMP/global" 'console.log(welcome(), vm_modules());
!# import "vm"
function vm_modules() { for (m in vm.modules()) { if (m.name == "greeter") { return m.functions; } } return 0; }'
check "a global function, without importing anything" '[ $r -eq 0 ] && has "welcome 4"'
run "$TMP/global" "$hello"
check "and its module" 'has "I am global"'
run "$TMP/old" "$hello"
check "one of another version of the SDK is not used, and it says what to do" '! has "I am old" && has "old/libgreeter.so was built for version 2 of the plugin API" && has "build it again with the SDK of this Kintsugi"'
check "it says it once" '[ "$(echo "$out" | grep -c "version 2")" -eq 1 ]'
printf 'not a library' > broken/libbad.so
run "$TMP/broken:$TMP/first" "$hello"
check "a broken library does not stop the others" 'has "libbad.so is not a library that can be read" && has "I am first"'
rm broken/libbad.so

echo "What a descriptor says"
run "$TMP/first" '!# import "greeter"
console.log("tag", <row/>);'
check "markup: the tags call its element" '[ $r -eq 0 ] && has "tag row"'
compile "$TMP/first" 'function Card() { return <row/>; }'
check "also in a file that does not import it" '[ $r -eq 0 ]'
# Salvo que en esta compilación haya uno instalado (cmake --install de Trama).
if ! grep -qs '^markup yes' "$(dirname "$CTL")"/plugins/*.plugin; then
compile "" 'var x = <row/>;'
check "without a plugin that gives it, an error with its line" '[ $r -ne 0 ] && has "p.pz:1" && has "no plugin installed gives the markup <row>"'
fi
run "$TMP/first" '!# import "greeter"
function asked() { return "found"; }
console.log("by name:", greeter.load());'
check "by_name: the program keeps the names of its functions" 'has "by name: found"'
run "$TMP/first" '!# import "greeter"
function asked() { return "found"; }
console.log("by name:", greeter.page("x"));'
check "by_name NAME text: with a literal text" 'has "by name: found"'
mkdir docs && echo hello > docs/a.greet
out=$(KINTSUGI_PLUGIN_PATH="$TMP/first" "$CTL" --theme nord --frames 5 docs/a.greet 2>&1); r=$?
check "opens: kintsugictl opens the file with it" '[ $r -eq 0 ] && has "first opens a.greet, theme nord, frames 5, check 0"'
out=$(KINTSUGI_PLUGIN_PATH="$TMP/first" "$CTL" --check docs/a.greet 2>&1); r=$?
check "and exits with its code" '[ $r -eq 3 ] && has "check 1"'
out=$(KINTSUGI_PLUGIN_PATH="" "$CTL" docs/a.greet 2>&1); r=$?
check "no plugin opens it" '[ $r -eq 1 ] && has "no plugin installed opens this file"'
mkdir only && cp first/greeter.plugin only/
out=$(KINTSUGI_PLUGIN_PATH="$TMP/only" "$CTL" docs/a.greet 2>&1); r=$?
check "its library is missing" '[ $r -eq 1 ] && has "libgreeter.so does not exist"'

echo "kintsugictl check and the tags"
# look CÓDIGO: check de p.pz con el plugin que las comprueba.
look() {
    printf '%s\n' "$1" > p.pz
    out=$(KINTSUGI_PLUGIN_PATH="$TMP/${2:-first}" "$CTL" check p.pz 2>&1); r=$?
}
look 'var n = 8;
var x = <row a="1" b={2} c={n} {...{d: 1}} e={null} f>
    Hi {n} <Card g="2"><box h="3"/></Card>
    {n > 1 && <only i={"4"}/>}
    <><last/></>
</row>;
function Card(props) { return props.children; }'
check "what is written in a tag, with its file and line" '[ $r -eq 1 ] && has "p.pz:2: row: a=1 b=2 c=? ... f=yes (Hi ) (last)" && has "2 | var x = <row"'
check "the tags inside a component or an expression go on their own" 'has "p.pz:3: box: h=3" && has "p.pz:4: only: i=4" && has "p.pz:5: last:"'
check "a component is not checked" '! has "Card:"'
check "and it says how many files" 'has "1 file, 1 with errors"'
look 'var x = <fine a="1"/>;'
check "without errors" '[ $r -eq 0 ] && has "1 file, 0 with errors"'
look 'var x = <row a="1"/>;' global
check "a plugin that does not check them: as always" '[ $r -eq 0 ] && has "1 file, 0 with errors"'
mkdir tags && echo 'function Bad() { return <row/>; }' > tags/bad.pz
for f in one two; do printf '!# import "./bad.pz" in b\nvar x = b.Bad;\n' > tags/$f.pz; done
out=$(KINTSUGI_PLUGIN_PATH="$TMP/first" "$CTL" check tags 2>&1); r=$?
check "a file that two programs import is told once" '[ $r -eq 1 ] && [ "$(echo "$out" | grep -c "bad.pz:1: row:")" -eq 1 ] && has "3 files, 1 with errors"'
compile "$TMP/first" 'var x = <row a="1"/>;'
check "compiling does not check them" '[ $r -eq 0 ] && ! has "row:"'

echo "kintsugictl module sources"
printf '!# import "./tags/two.pz" in t\n!# connect "./mod.pz" in m\nvar x = m.f();\n' > app.pz
printf '!# module\n!# export f\nfunction f() { return 1; }\n' > mod.pz
echo 'function Bad() { return 1; }' > tags/bad.pz
files() { echo "$out" | sed -n 's,^source .*/,,p' | sort -u | tr '\n' ' '; }
out=$("$CTL" module sources app.pz 2>&1); r=$?
check "what a program is made of, with its modules" '[ $r -eq 0 ] && [ "$(files)" = "app.pz bad.pz mod.pz two.pz " ]'
echo 'var = 1;' > tags/bad.pz
out=$("$CTL" module sources app.pz 2>&1); r=$?
check "also if it does not compile" '[ $r -eq 1 ] && files | grep -q "app.pz bad.pz"'

echo "Orders and templates"
mkdir -p added/tools added/kind/sub again
cat > added/adds.plugin <<'END'
# Sin module ni biblioteca: solo añade a kintsugictl.
order hello tools/hello.pz Says hello
order native tools/native   Runs a program
order gone tools/gone Is not there
order status tools/hello.pz Never used
template small kind A small project
END
printf 'console.log("hello", args(), env("KINTSUGI_CLI") != null);\nif (args().includes("bad")) { exit(7); }\n' > added/tools/hello.pz
printf '#!/bin/sh\necho "native $# $1 $KINTSUGI_CLI"; read line; echo "$line"; exit 5\n' > added/tools/native; chmod +x added/tools/native
printf '{{title}}\n{{module}}with\n{{no-module}}without\n' > added/kind/sub/a.txt; echo x > added/kind/.hidden
printf 'order hello other.pz Another one\n' > again/again.plugin; echo 'console.log("another");' > again/other.pz
added() { out=$(echo typed | KINTSUGI_PLUGIN_PATH="$TMP/added:$TMP/again" "$CTL" "$@" 2>&1); r=$?; }
added hello a "b c" --help
check "order: a .pz, with its arguments; the first folder wins" '[ $r -eq 0 ] && has "hello [a, b c, --help] true" && ! has another'
added hello bad; check "it exits with its code" '[ $r -eq 7 ]'
added native "x y"
check "a program takes its place: arguments, input, code and who called it" '[ $r -eq 5 ] && has "native 1 x y $(readlink -f "$CTL")" && has typed'
added gone; check "one whose program is missing" '[ $r -eq 1 ] && has "tools/gone: No such file" && has "install its plugin again"'
added nothere; check "one that does not exist" '[ $r -eq 1 ] && has "unknown order \"nothere\""'
added --help
check "the help shows them, but not one with the name of an order of kintsugictl" 'has "native                 Runs a program" && ! has "Never used" && ! has "Another one"'
out=$(KINTSUGI_PLUGIN_PATH= "$CTL" hello 2>&1); r=$?
check "without its plugin there is no order" '[ $r -eq 1 ] && has "unknown order"'
added init --help; check "template: init says it" 'has "small          A small project"'
added init "$TMP/made" --template small
check "and copies it, with what is hidden" '[ $r -eq 0 ] && [ "$(cat made/sub/a.txt)" = "made
without" ] && [ -f made/.hidden ] && [ ! -e made/main.pz ]'
added init other --template nope; check "one that does not exist" '[ $r -eq 1 ] && [ ! -e other ] && has "there is no template \"nope\""'
added init other --template; check "without its name" '[ $r -eq 1 ] && [ ! -e other ]'
printf 'order Bad x y\n' > broken/bad.plugin;               broken "an order with a bad name" '\"order\" needs a name'
printf 'module bad\norder good x\n' > broken/bad.plugin;    broken "or without what it does" '\"order\" needs a name'
printf 'order good x y\nwindow perhaps\n' > broken/bad.plugin
out=$(KINTSUGI_PLUGIN_PATH="$TMP/broken" "$CTL" good 2>&1); r=$?
check "a broken descriptor adds nothing" '[ $r -eq 1 ] && has "unknown order"'
printf 'template good x\n' > broken/bad.plugin;             broken "a template without what it is" '\"template\" needs a name'

echo "kintsugictl plugin"
mkdir both && cp first/libgreeter.so first/greeter.plugin both/
cp "$BUILT/libsecond.so" both/libgreeter-lite.so; cp first/greeter.plugin both/greeter-lite.plugin
both() { out=$(KINTSUGI_PLUGIN_PATH="$TMP/both" "$CTL" "$@" 2>&1); r=$?; }
printf '%s\n' "$hello" > p.pz
both p.pz
check "of two that give a module, the one with its name" 'has "I am first" && ! has "second"'
both --use greeter=greeter-lite p.pz
check "--use, by name" 'has "I am second"'
both --use greeter=greeter-lite docs/a.greet
check "also to open files" 'has "second opens a.greet"'
both --use "greeter=$BUILT/libsecond.so" p.pz
check "--use, by path" 'has "I am second"'
KINTSUGI_USE=greeter=greeter-lite; export KINTSUGI_USE
both p.pz; check "KINTSUGI_USE" 'has "I am second"'
both --use greeter=greeter p.pz; check "--use goes first" 'has "I am first"'
unset KINTSUGI_USE
both --use greeter=nope p.pz
check "one that is not there" '[ $r -eq 1 ] && has "--use:" && has "libnope.so does not exist"'
both --use nope p.pz
check "or is not MODULE=NAME" '[ $r -eq 1 ] && has "is not MODULE=NAME"'
both plugin use greeter nope
check "use: a broken choice is not saved" '[ $r -eq 1 ] && has "libnope.so does not exist" && [ ! -e config/kintsugi/plugins.conf ]'
both plugin use greeter "$BUILT/libold.so"
check "nor one of another version of the SDK" '[ $r -eq 1 ] && has "build it again with the SDK of this Kintsugi" && [ ! -e config/kintsugi/plugins.conf ]'
both plugin use other greeter-lite
check "nor one that gives another module" '[ $r -eq 1 ] && has "does not give the module other"'
both plugin use greeter greeter-lite
check "use" '[ $r -eq 0 ] && grep -qx "greeter=greeter-lite" config/kintsugi/plugins.conf'
both p.pz; check "it is the one from now on" 'has "I am second"'
both plugin greeter
check "what there is and who chose it" '[ $r -eq 0 ] && has "1.0.0  Test plugin second" && has "chosen by: plugins.conf" && has "* greeter-lite" && ! has "* greeter "'
both plugin path greeter
check "path" '[ "$out" = "$TMP/both/libgreeter-lite.so" ]'
out=$(KINTSUGI_PLUGIN_PATH="$TMP/first" "$CTL" p.pz 2>&1); r=$?
check "a saved choice that is gone: it says so and goes on" '[ $r -eq 0 ] && has "using the usual greeter" && has "I am first"'
both plugin reset greeter
both p.pz; check "reset" 'has "I am first" && ! grep -q greeter config/kintsugi/plugins.conf'
both plugin; check "the list" 'has "* greeter " && has "greeter (greeter-lite)"'

echo "Removing one"
# En una carpeta de datos de prueba: los plugins, en DATOS/plugins, y sin root.
P=$TMP/removing/plugins; mkdir -p "$P/tool/deep" "$TMP/outside" config/kintsugi
printf 'module greeter\n' > "$P/greeter.plugin"; : > "$P/libgreeter.so"; : > "$P/libfs.so"; : > "$P/libgreeter-lite.so"
printf 'order tool tool/run.pz A tool\n' > "$P/tool.plugin"; : > "$P/tool/deep/file"; : > "$TMP/outside/kept"
ln -s "$TMP/outside" "$P/tool/link"
printf 'template t tool/deep x\n' > "$P/other.plugin"
printf 'greeter=greeter\nmore=other\n' > config/kintsugi/plugins.conf
remove() { out=$(KINTSUGI_DATA="$TMP/removing" KINTSUGI_INSTALLER="$INSTALLER" "$CTL" plugin remove "$@" < /dev/null 2>&1); r=$?; }
remove greeter
check "not without being asked" '[ $r -eq 1 ] && has "use --yes" && [ -e "$P/libgreeter.so" ]'
remove fs --yes
check "not the ones of Kintsugi" '[ $r -eq 1 ] && has "part of Kintsugi" && [ -e "$P/libfs.so" ]'
out=$("$INSTALLER" --data "$TMP/removing" plugin-remove fs 2>&1); r=$?
check "nor with the installer" '[ $r -eq 1 ] && has "part of Kintsugi" && [ -e "$P/libfs.so" ]'
remove ../outside --yes; check "not a path" '[ $r -eq 1 ] && has "is not the name of a plugin"'
remove nope --yes; check "not one that is not there" '[ $r -eq 1 ] && has "there is no plugin"'
remove tool --yes
check "not one that another needs" '[ $r -eq 1 ] && has "\"other\" uses files of \"tool\"" && [ -e "$P/tool/deep/file" ]'
rm "$P/other.plugin"
cp "$(command -v sleep)" "$P/tool/run"; "$P/tool/run" 60 & SLEEP=$!
i=0; while [ $i -lt 50 ] && [ "$(readlink "/proc/$SLEEP/exe")" != "$(realpath "$P/tool/run")" ]; do sleep 0.1; i=$((i + 1)); done
remove tool --yes
check "not one with a program running" '[ $r -eq 1 ] && has "is running" && [ -e "$P/tool.plugin" ] && [ -e "$P/tool/run" ]'
kill "$SLEEP"; wait "$SLEEP" 2>/dev/null
remove tool --yes
check "its folder goes, not what its links point to" '[ $r -eq 0 ] && [ ! -e "$P/tool" ] && [ ! -e "$P/tool.plugin" ] && [ -e "$TMP/outside/kept" ]'
remove greeter --yes
check "its library goes, and the choice of it" '[ $r -eq 0 ] && [ "$(ls "$P" | tr "\n" " ")" = "libfs.so libgreeter-lite.so " ] && [ "$(cat config/kintsugi/plugins.conf)" = more=other ]'
rm config/kintsugi/plugins.conf

echo "kintsugid"
# Los que dan una función global se abren al arrancar: están en su mapa de memoria.
mkdir data
KINTSUGI_PLUGIN_PATH="$TMP/global" \
    "$KINTSUGID" --data "$TMP/data" --test-permissions yes > daemon.out 2>&1 &
PID=$!
i=0
while [ $i -lt 300 ] && ! grep -q 'libmain\.so' "/proc/$PID/maps" 2>/dev/null; do sleep 0.1; i=$((i + 1)); done
sleep 0.5
grep -o '/[^ ]*\.so[.0-9]*$' "/proc/$PID/maps" > maps; out=$(cat daemon.out maps)
check "ignores KINTSUGI_PLUGIN_PATH" 'grep -q "libmain\.so" maps && ! grep -q greeter maps'
kill -TERM "$PID"; wait "$PID" 2>/dev/null; PID=
exit $fails
