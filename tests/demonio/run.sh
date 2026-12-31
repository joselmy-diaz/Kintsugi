#!/bin/sh
# Las órdenes del demonio de kintsugictl (ctl/daemon.pz) con un demonio de prueba, sin
# tocar el sistema: carpeta de datos temporal (--data) y polkit falso
# (--test-permissions yes).
# Uso: run.sh kintsugictl kintsugid kintsugi-installer dir
set -u
CTL=$1; KINTSUGID=$2; INSTALLER=$3; SOURCES=$4
TMP=$(mktemp -d "${TMPDIR:-/tmp}/kintsugi-demonio.XXXXXX")
export KINTSUGI_DATA="$TMP/data" KINTSUGI_SOCKET="$TMP/data/kintsugi.sock"
export KINTSUGI_INSTALLER="$INSTALLER" KINTSUGI_CLI="$CTL" NO_COLOR=1
export TMPDIR="$TMP/tmp"
# TSan espera 1 s al acabar cada proceso, y aquí hay más de cien kintsugictl: para
# ellos, 50 ms. El demonio, que es el que tiene hilos, con la espera de siempre.
DAEMON_TSAN=${TSAN_OPTIONS:-}
export TSAN_OPTIONS="$DAEMON_TSAN atexit_sleep_ms=50"
fails=0
PID=
MODE=yes

ok()  { printf '  ok   %s\n' "$1"; }
bad() { printf '  MAL  %s\n' "$1"; fails=$((fails + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }
d() { "$CTL" daemon "$@"; }

stop_daemon() {
    [ -n "$PID" ] || return 0
    kill -TERM "$PID" 2>/dev/null
    i=0; while kill -0 "$PID" 2>/dev/null && [ $i -lt 40 ]; do sleep 0.1; i=$((i + 1)); done
    kill -KILL "$PID" 2>/dev/null; wait "$PID" 2>/dev/null; PID=
}
clean() { stop_daemon >/dev/null 2>&1; rm -rf "$TMP"; }
trap clean EXIT INT TERM

# El socket aparece antes de que el demonio cargue sus scripts y no contesta
# hasta entonces: se espera (hasta 60 s) a que conteste a hello.
start_daemon() {
    TSAN_OPTIONS=$DAEMON_TSAN "$KINTSUGID" --data "$TMP/data" --test-permissions "$MODE" >> "$TMP/daemon.out" 2>&1 &
    PID=$!
    i=0; while [ ! -S "$KINTSUGI_SOCKET" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
    python3 - "$KINTSUGI_SOCKET" <<'PY' || echo "  (the daemon did not answer hello in 60 s)"
import socket, sys
s = socket.socket(socket.AF_UNIX); s.settimeout(60); s.connect(sys.argv[1])
s.sendall(b"hello\n"); s.recv(4096)
PY
}

# Espera (hasta 5 s) a que la orden $1 dé una salida con $2.
wait_text() {
    i=0
    while [ $i -lt 50 ]; do
        if eval "$1" 2>/dev/null | grep -q -- "$2"; then return 0; fi
        sleep 0.1; i=$((i + 1))
    done
    return 1
}

mkdir -p "$TMP/tmp" && cp "$SOURCES"/*.pz "$SOURCES"/*.py "$TMP/"
cd "$TMP" || exit 1

echo "Without a daemon"
out=$(d status 2>&1); r=$?
check "status gives 2" '[ $r -eq 2 ]'
out=$(d --help 2>&1); r=$?
check "help" '[ $r -eq 0 ] && echo "$out" | grep -q "permissions grant"'
d bogus > /dev/null 2>&1; r=$?
check "an unknown order gives 1" '[ $r -eq 1 ]'
"$CTL" status > /dev/null 2>&1; r=$?
check "kintsugictl status (without daemon) gives 2" '[ $r -eq 2 ]'

echo "Install"
start_daemon
d install counter.pz --yes > install.out 2>&1; r=$?
check "install gives 0" '[ $r -eq 0 ]'
check "shows its permissions" 'grep -q "home\.\*" install.out'
check "token, .pz and .kbc" '[ -f data/scripts/counter.token ] && [ -f data/scripts/counter.kbc ] && [ -f data/scripts/counter.pz ]'
check "no temporary .kbc left" '[ -z "$(ls tmp)" ]'
check "it runs in the daemon" 'wait_text "d logs counter" "lights: on"'
d install files.pz --yes > /dev/null 2>&1
check "fs does nothing in the daemon" 'wait_text "d logs files" "files given: 0" && [ "$(d logs files | grep -c "fs\.[a-z_]* is not available")" -ge 6 ] && [ ! -e /tmp/kintsugi-never-created ]'
d remove files --yes > /dev/null 2>&1
check "status shows it" 'wait_text "d status" "counter"'
d status --json > status.json 2>&1
check "status --json" 'python3 -c "import json,sys; j=json.load(open(\"status.json\")); sys.exit(0 if any(s[\"name\"]==\"counter\" for s in j[\"scripts\"]) else 1)"'
d install counter.pz --yes > again.out 2>&1
check "reinstall: the permissions do not change" 'grep -q "do not change" again.out'
d install nope.pz --yes > /dev/null 2>&1; r=$?
check "a missing file gives 1" '[ $r -eq 1 ]'
d install counter.pz --name "Bad Name" --yes > /dev/null 2>&1; r=$?
check "an invalid name gives 1" '[ $r -eq 1 ]'

printf 'console.log(1);\n' > asked.pz
echo n | d install asked.pz > asked.out 2>&1; r=$?
check "without an answer nothing is installed nor left behind" '[ $r -eq 1 ] && grep -q "Nothing was installed" asked.out && [ ! -e data/scripts/asked.token ] && [ -z "$(ls tmp)" ]'
printf 'console.log(1;\n' > asked.pz
d install asked.pz --yes > /dev/null 2>&1; r=$?
check "nor with errors" '[ $r -eq 1 ] && [ -z "$(ls tmp)" ]'

echo "Modules"
d install reader.pz --yes > reader.out 2>&1; r=$?
check "install gives 0" '[ $r -eq 0 ]'
check "installs notes first" 'grep -q "Install module notes.pz" reader.out && [ -f data/scripts/notes.token ]'
check "reader uses it" 'wait_text "d logs reader" "reader: 1"'
d install busy.pz --yes > busy.out 2>&1; r=$?
check "a module with a slow call" '[ $r -eq 0 ] && wait_text "d logs busy" "busy: calling"'
d install watcher.pz --yes > watcher.out 2>&1
i=0; while [ $i -lt 30 ] && ! d logs watcher 2>/dev/null | grep -q "watcher:"; do sleep 0.5; i=$((i + 1)); done
check "reading a variable does not wait for the slow call" 'd logs watcher | grep -q "watcher: value ok fast"'

echo "Calls that do not end"
raw() { python3 raw.py "$KINTSUGI_SOCKET" "$@"; }
d install loopy.pz --yes > loopy.out 2>&1
check "the module serves" 'wait_text "raw 5 \"request modules.use loopy\" \"module_call loopy fine\"" "\[2,4\]"'
raw 5 "request modules.use loopy" "module_call loopy hidden" "module_call loopy commented" > hidden.out 2>&1
check "names in comments are not exported" '[ "$(grep -c not_exported hidden.out)" -eq 2 ] && ! grep -q secret hidden.out'
raw 20 "request modules.use loopy" "module_call loopy spin" > spin.out 2>&1
check "a loop inside a map stops at the time limit" 'grep -q "timeout" spin.out'
check "the module still works" 'raw 5 "request modules.use loopy" "module_call loopy fine" | grep -q "\[2,4\]"'
raw 20 "request modules.use loopy" "module_call loopy sleep" > sleep.out 2>&1 & waiting=$!
sleep 0.5
check "a module that waits inside a call can be stopped" 'timeout 10 "$CTL" daemon stop loopy | grep -q "loopy stopped" && raw 5 hello | grep -q "\"ok\":true"'
wait $waiting
d remove loopy --yes > /dev/null 2>&1
printf '[1].map(x => { while (true) { x += 1; } return x; });\n' > spinner.pz
d install spinner.pz --yes > /dev/null 2>&1; sleep 0.3
check "a script with a loop inside a map can be stopped" 'timeout 10 "$CTL" daemon stop spinner | grep -q "spinner stopped"'
d remove spinner --yes > /dev/null 2>&1

echo "Global state on disk"
raw 5 "request state.write keep.* state.read keep.*" "write keep.a 1" "write keep.deep NEST:62" "write keep.toodeep NEST:63" > deep.out 2>&1
check "too many levels are rejected" '[ "$(grep -c "\"ok\":true" deep.out)" -eq 3 ] && tail -n 1 deep.out | grep -q "nested too deeply"'
stop_daemon; start_daemon
check "the deepest value survives a restart" 'raw 5 "request state.read keep.*" "read keep.a" "read keep.deep" | grep -c "\"exists\":true" | grep -q 2'
stop_daemon
state=$(find data -name global.json)
python3 - "$state" <<'PY'
import sys
p = sys.argv[1]
lines = open(p).read().split("\n")
lines = [('{' if i == 0 else '') + '"keep.deep":{"v":[broken,"d":"x"},' if '"keep.deep"' in l else l for i, l in enumerate(lines)]
open(p, "w").write("\n".join(lines))
PY
start_daemon
check "a damaged file: the other keys are recovered" 'raw 5 "request state.read keep.*" "read keep.a" | grep -q "\"value\":1"'
check "and the damaged one is kept" 'grep -q broken "$state".corrupt-*'

# Reiniciar y los datos estropeados, en checks/module_data.py.
echo "Data of a module"
d install store.pz --yes > /dev/null 2>&1
value() { raw 5 "request modules.use store" "module_get store value"; }
check "a call changes it" 'raw 5 "request modules.use store" "module_call store set [\"kept\"]" | grep -q "\"value\":\"kept\""'
# Al pasar a un Kintsugi con otra versión de bytecode (el byte 4 de un .kbc):
# el módulo no arranca hasta reinstalarlo, y sus datos siguen ahí.
older() { printf '\011' | dd of="$1" bs=1 seek=4 conv=notrunc 2> /dev/null; }
d install hello_app.pz --name old_app --yes > /dev/null 2>&1
stop_daemon
older data/state/modules/store.kbc
start_daemon
check "data saved by another version is read" 'wait_text value "\"value\":\"kept\""'
older data/scripts/store.kbc; older data/scripts/old_app.kbc
d permissions grant store state.read "garden.*" > /dev/null 2>&1   # los firma otra vez
d permissions grant old_app state.read "garden.*" > /dev/null 2>&1
stop_daemon; start_daemon
check "a module of another version says to install it again" 'wait_text "d status" "store.kbc: install the script again"'
check "and so does an app" 'd run old_app 2>&1 | grep -q "install it again"'
d install store.pz --yes > /dev/null 2>&1; d install hello_app.pz --name old_app --yes > /dev/null 2>&1
check "installed again, the module has its data" 'wait_text value "\"value\":\"kept\""'
check "nothing was set aside" '[ -z "$(ls data/state/modules | grep corrupt)" ]'
check "installed again, the app opens" 'd run old_app z 2>&1 | grep -q "app args: \[z\]"'
d remove old_app --yes > /dev/null 2>&1
d remove store --yes > /dev/null 2>&1

echo "Directives that do not exist"
# Una app mal declarada no puede acabar corriendo en el demonio, ni al instalar
# ni si ya estaba instalada (la firma vale: la escribió el instalador).
for word in aplicacion; do   # cuáles son desconocidas: test_directives.c
    printf '!# %s\nconsole.log("it ran");\n' $word > unknown.pz
    d install unknown.pz --yes > unknown.out 2>&1; r=$?
    check "install refuses !# $word" '[ $r -eq 1 ] && grep -q "unknown directive: !# $word" unknown.out && [ ! -e data/scripts/unknown.token ]'
done
printf '!# module\n!# export f for users\nfunction f() { return 1; }\n' > audience.pz
d install audience.pz --yes > unknown.out 2>&1; r=$?
check "install refuses  for users : the daemon has no accounts" '[ $r -eq 1 ] && grep -q "there are no accounts" unknown.out && [ ! -e data/scripts/audience.token ]'
printf '!# module\n!# export f\n!# import "accounts"\nfunction f() { return accounts.user(); }\n' > audience.pz
d install audience.pz --yes > unknown.out 2>&1; r=$?
check "nor accounts" '[ $r -eq 1 ] && grep -q "there are no accounts" unknown.out && [ ! -e data/scripts/audience.token ]'
# Lo que el compilador y el demonio no leen igual: no se instala, o una app correría en el demonio.
refused() {
    printf "$1" > two.pz; d install two.pz --yes > two.out 2>&1; r=$?
    [ $r -eq 1 ] && grep -q "cannot tell if this is an app" two.out && [ ! -e data/scripts/two.token ] && [ -z "$(ls tmp)" ]
}
check "install refuses an !# app behind code" 'refused "console.log(1); !# app\n"'
check "and one behind a comment" 'refused "/* a */ !# app\nconsole.log(1);\n"'
check "and one inside a text" 'refused "var a = \"x\n!# app\n\";\nconsole.log(a);\n"'
printf '#! app\nconsole.log("it ran");\n' > two.pz
d install two.pz --yes > /dev/null 2>&1
check "#! app is an app too" 'd run | grep -q "two" && d run two 2>&1 | grep -q "it ran" && d status --json | grep -q "\"name\":\"two\",\"restarts\":0,\"state\":\"app\""'
d start two > order.out 2>&1; r=$?
check "start of an app is an error" '[ $r -eq 1 ] && grep -q "is an app, it does not run in the daemon" order.out'
d remove two --yes > /dev/null 2>&1
printf 'console.log("it ran");\n' > unknown.pz
"$CTL" unknown.pz -o unknown.kbc > /dev/null 2>&1
# old_install NOMBRE TEXTO [PERMISO ALCANCE]: lo instala como lo haría un kintsugictl que sí la entendía.
old_install() {
    name=$1; printf "$2" > old.pz; shift 2
    python3 - old.pz unknown.kbc <<'PY' | "$INSTALLER" --data "$TMP/data" install "$name" "$@" > /dev/null
import sys
out = sys.stdout.buffer
out.write(b"KINTSUGI-PACKAGE 1\n")
for kind, path in (("pz", sys.argv[1]), ("kbc", sys.argv[2])):
    data = open(path, "rb").read()
    out.write(b"%s %d\n" % (kind.encode(), len(data)) + data + b"\n")
PY
}
old_install oldapp '!# aplicacion\nconsole.log("it ran");\n' state.read 'home.*'
check "an installed one is not loaded, and says why" 'wait_text "d permissions oldapp" "does not know !# aplicacion" && wait_text "d status" "invalid token"'
check "it did not run in the daemon" '! d logs oldapp 2>&1 | grep -q "it ran"'
check "nor can it be opened" '! d run oldapp 2>&1 | grep -q "it ran"'
check "a name in a comment or in project.pz does not count" 'old_install fine "// !# aplicacion\n/*\n!# modulo\n*/\nconsole.log(1);\n" && wait_text "d logs fine" "it ran"'
d install store.pz --yes > /dev/null 2>&1
raw 5 "request modules.use store" "module_call store set [\"mine\"]" > /dev/null 2>&1
sed 's/^!# module/!# modulo/; s/^!# export/!# exportar/' store.pz > store_old.pz
old_install store "$(cat store_old.pz)"
check "a module with an old directive stops, and keeps its data" 'wait_text "d permissions store" "does not know !# modulo" && [ -s data/state/modules/store.kbc ]'
for order in start reload; do
    d $order store > order.out 2>&1; r=$?
    check "$order of a script with an invalid token is an error" '[ $r -eq 1 ] && grep -q "the token of \"store\" is not valid" order.out'
done
d remove store --yes > order.out 2>&1
check "removing it keeps its data, and says so" 'grep -q "the data it saved was kept" order.out && wait_text "d logs daemon" "saved module data was kept in .*store.kbc" && [ -s data/state/modules/store.kbc ]'
stop_daemon; start_daemon
d install store.pz --yes > /dev/null 2>&1
check "installed again, its data is back" 'wait_text value "\"value\":\"mine\""'
old_install guarded '!# module\n!# export f for users\nfunction f() { return 1; }\n'
check "nor is one loaded" 'wait_text "d permissions guarded" "does not know !# export ... for"'
for name in oldapp fine store guarded; do d remove $name --yes > /dev/null 2>&1; done

echo "Options that do not exist"
printf '!# permission state.read "home.*"\nconsole.log(1);\n' > options.pz
d install options.pz --sin-permisos --yes > options.out 2>&1; r=$?
check "install does not skip one" '[ $r -eq 1 ] && grep -q "unknown option --sin-permisos" options.out && [ ! -e data/scripts/options.token ]'
d remove counter --si > options.out 2>&1; r=$?
check "nor does remove" '[ $r -eq 1 ] && grep -q "unknown option --si" options.out && [ -e data/scripts/counter.token ]'
check "the protocol does not know the old orders" 'raw 5 estado "request estado.leer home.*" > old.out; grep -q "unknown command\|usage" old.out && grep -q "unknown permission: estado.leer" old.out'

echo "Permissions"
check "list" 'd permissions | grep -q "counter"'
check "verify" 'd permissions verify | grep -q "All tokens are valid"'
d permissions grant counter state.read "garden.*" > /dev/null 2>&1; r=$?
check "grant" '[ $r -eq 0 ] && d permissions counter | grep -q "garden"'
d permissions revoke counter state.read "garden.*" > /dev/null 2>&1; r=$?
check "revoke" '[ $r -eq 0 ] && ! d permissions counter | grep -q "garden"'
check "the token is still valid" 'd permissions verify | grep -q "All tokens are valid"'

echo "Control"
check "stop" 'd stop counter | grep -q "counter stopped"'
check "start" 'd start counter | grep -q "counter started"'
check "reload" 'd reload counter | grep -q "counter reloaded"'
d stop nope > /dev/null 2>&1; r=$?
check "a script that does not exist gives 1" '[ $r -eq 1 ]'

echo "Clients that die while they wait"
if python3 dead_client.py "$KINTSUGI_SOCKET" "$PID" > dead.out 2>&1; then ok "the daemon does not spin, and a half-closed client gets its answer"
else bad "the daemon does not spin, and a half-closed client gets its answer"; cat dead.out; fi

echo "Memory"
check "root and scripts" 'd memory | grep -q "root"'

echo "Apps"
d install hello_app.pz --yes > app.out 2>&1; r=$?
check "install gives 0" '[ $r -eq 0 ] && grep -q "kintsugictl run hello_app" app.out'
check "run lists it" 'd run | grep -q "hello_app"'
check "run opens it with its arguments" 'd run hello_app x y 2>&1 | grep -q "app args: \[x, y\]"'

printf '!# app\n!# permission state.read "home.*"\nconsole.log("with permissions");\n' > perm_app.pz
d install perm_app.pz --yes > /dev/null 2>&1
stop_daemon; MODE=no; start_daemon   # polkit dice que no a todo
check "an app without permissions opens without asking" 'd run hello_app z 2>&1 | grep -q "app args: \[z\]"'
check "an app with permissions asks before it opens" '! d run perm_app 2>&1 | grep -q "with permissions"'
stop_daemon; MODE=yes; start_daemon
d remove perm_app --yes > /dev/null 2>&1

echo "Applications menu"
entry=data/share/applications
check "an app without project.pz has an entry" '[ -f $entry/kintsugi-hello_app.desktop ] && grep -q "^Name=Hello app$" $entry/kintsugi-hello_app.desktop'
check "a terminal app opens in a terminal" 'grep -q "^Terminal=true$" $entry/kintsugi-hello_app.desktop'
check "a daemon script has no entry" '[ ! -e $entry/kintsugi-counter.desktop ]'
mkdir -p menu/assets
printf '!# app\n!# import "trama"\nfunction App() { return <ui/>; }\ntrama.window(App);\n' > menu/viewer.pz
printf '!# name "My \\"best\\" viewer"  // comment\n!# icon "./assets/icon.png"\n' > menu/project.pz
d install menu/viewer.pz --yes > noicon.out 2>&1; r=$?
check "a missing icon is an error and nothing is installed" '[ $r -eq 1 ] && grep -q "there is no file" noicon.out && [ ! -e data/scripts/viewer.token ]'
printf '\211PNG\r\n\032\n\000\000binary' > menu/assets/icon.png
d install menu/viewer.pz --yes > viewer.out 2>&1; r=$?
check "install with !# name and !# icon" '[ $r -eq 0 ] && grep -q "applications menu" viewer.out && grep -q "^Name=My \"best\" viewer$" $entry/kintsugi-viewer.desktop'
check "the icon is copied byte by byte" 'cmp menu/assets/icon.png "$(sed -n "s/^Icon=//p" $entry/kintsugi-viewer.desktop)"'
check "a window app opens without a terminal, with its window class" 'grep -q "^Terminal=false$" $entry/kintsugi-viewer.desktop && grep -q "^StartupWMClass=kintsugi-viewer$" $entry/kintsugi-viewer.desktop'
if command -v desktop-file-validate > /dev/null; then
    check "the entries are valid" 'desktop-file-validate $entry/*.desktop'
fi
# Exec, tal como lo abriría el menú.
check "its Exec opens the app" 'eval "$(sed -n "s/^Exec=//p" $entry/kintsugi-hello_app.desktop)" 2>&1 | grep -q "app args"'
printf '!# app\nconsole.log(1);\n!# icon "x.png"\n' > wrong.pz
check "!# icon outside project.pz says where it goes" '"$CTL" wrong.pz 2>&1 | grep -q "goes in the project.pz"'
printf '!# icon ./assets/icon.png\n' > menu/project.pz
d install menu/viewer.pz --yes > quotes.out 2>&1; r=$?
check "!# icon without quotes is an error" '[ $r -eq 1 ] && grep -q "needs the path of an image" quotes.out'

mkdir -p titled && printf '!# app\nconsole.log("titled");\n' > titled/main.pz
printf '!# name "  My Café: 2nd "\n' > titled/project.pz
d install titled/main.pz --yes > titled.out 2>&1
check "a main.pz is installed with the name of its project" 'd run my-caf-2nd 2>&1 | grep -q titled && [ ! -e data/scripts/main.token ]'
d install titled/main.pz --name other --yes > /dev/null 2>&1
check "--name wins over the name of the project" 'd run other 2>&1 | grep -q titled'
d remove my-caf-2nd --yes > /dev/null 2>&1; d remove other --yes > /dev/null 2>&1

echo "Files of an app"
mkdir -p menu/app menu/themes/deep outside && echo keep > outside/keep.txt
echo blue > menu/themes/deep/a.conf
cat > menu/app/reader.pz <<'PZ'
!# app
!# import "fs"
console.log("theme:", fs.read("../themes/deep/a.conf"));
PZ
printf '!# files "./nope"\n' > menu/project.pz
d install menu/app/reader.pz --name files_app --yes > nofile.out 2>&1; r=$?
check "a missing path is an error" '[ $r -eq 1 ] && grep -q "there is no ./nope" nofile.out'
printf '!# files "../outside"\n' > menu/project.pz
d install menu/app/reader.pz --name files_app --yes > out.out 2>&1; r=$?
check "a path outside the project is an error" '[ $r -eq 1 ] && grep -q "not inside the project" out.out'
printf '!# files "./themes/", "assets"  // comment\n' > menu/project.pz
d install menu/app/reader.pz --name files_app --yes > files.out 2>&1; r=$?
mv menu/themes menu/moved
check "its code goes too, to open it in a browser" '[ "$(cat data/share/kintsugi/apps/files_app/main)" = app/reader.pz ] && [ -f data/share/kintsugi/apps/files_app/files/app/reader.pz ]'
check "the app reads its copy, without the project" '[ $r -eq 0 ] && d run files_app 2>&1 | grep -q "theme: blue"'
ln -s "$TMP/outside" data/share/kintsugi/apps/files_app/files/link
d remove files_app --yes > /dev/null 2>&1
check "remove deletes the copy and does not follow links" '[ ! -e data/share/kintsugi/apps/files_app ] && [ -f outside/keep.txt ]'
rm menu/project.pz
d remove viewer --yes > /dev/null 2>&1
check "remove takes away the entry and the icon" '[ ! -e $entry/kintsugi-viewer.desktop ] && [ -z "$(ls data/share/kintsugi/icons)" ]'

echo "Changes in development (!# dev)"
mkdir -p dev/lib dev/modules dev/assets && echo one > dev/assets/a.txt
printf '!# export word\nfunction word() { return "first"; }\n' > dev/lib/w.pz
printf '!# app\n!# import "./lib/w.pz" in w\n!# connect "./modules/devmod.pz" in m\nconsole.log("says", w.word());\n' > dev/devapp.pz
printf '!# module\n!# export n\nvar n = 1;\n' > dev/modules/devmod.pz
printf '!# files "./assets"\n!# dev "sometimes"\n' > dev/project.pz
d install dev/devapp.pz --yes > dev.out 2>&1; r=$?
check "an unknown mode is an error" '[ $r -eq 1 ] && grep -q "!# dev is" dev.out'
printf '!# files "./assets"\n!# dev "reinstall"\n' > dev/project.pz
d install dev/devapp.pz --yes > dev.out 2>&1; r=$?
record=data/share/kintsugi/dev/devapp.json
check "install keeps the hashes" '[ $r -eq 0 ] && grep -q "lib/w.pz" $record && grep -q "a.txt" $record'
d run devapp > dev.out 2>&1
check "nothing changed: it just opens" 'grep -q "says first" dev.out && ! grep -q "changed\|einstall" dev.out'
printf '!# app\nconsole.log("route", env("KINTSUGI_ROUTE"), args().length);\n' > routeapp.pz
d install routeapp.pz --yes > /dev/null 2>&1
d run 'routeapp#/notes/a%20b?x=1' one > dev.out 2>&1
check "run NAME#/ROUTE opens the app at a route" 'grep -qF "route /notes/a%20b?x=1 1" dev.out'
d remove routeapp --yes > /dev/null 2>&1
touch dev/lib/w.pz; d run devapp > dev.out 2>&1
check "the same content is not a change" '! grep -q "changed" dev.out'
sed -i s/first/second/ dev/lib/w.pz; d run devapp > dev.out 2>&1
check "an imported file changed: reinstalls and opens the new one" 'grep -q "changed since it was installed: lib/w.pz" dev.out && grep -q "says second" dev.out'
check "the module that is the same is not reinstalled" '! grep -q "devmod" dev.out'
sed -i s/1/2/ dev/modules/devmod.pz; d run devapp > dev.out 2>&1
check "a connected module changed" 'grep -q "Reinstalled devmod" dev.out && grep -q "says second" dev.out'
echo two > dev/assets/b.txt; d run devapp > dev.out 2>&1
check "a new file in !# files" 'grep -q "assets/b.txt" dev.out && [ -f data/share/kintsugi/apps/devapp/files/assets/b.txt ]'
echo 'function (' >> dev/lib/w.pz; d run devapp > dev.out 2>&1
check "with errors, the installed one opens" 'grep -q "already installed" dev.out && grep -q "says second" dev.out'
printf '!# export word\nfunction word() { return "third"; }\n' > dev/lib/w.pz
printf '!# files "./assets"\n!# permission state.read "home.*"\n!# dev "reinstall"\n' > dev/project.pz
d run devapp > dev.out 2>&1 < /dev/null
check "new permissions are never granted without asking" 'grep -q "says second" dev.out && ! d permissions devapp | grep -q "home"'
printf '!# files "./assets"\n!# dev "ask"\n' > dev/project.pz
d run devapp > /dev/null 2>&1
sed -i s/third/fourth/ dev/lib/w.pz; d run devapp > dev.out 2>&1 < /dev/null
check "ask without a terminal only says it" 'grep -q "Reinstall it with" dev.out && grep -q "says third" dev.out'
python3 answer.py n "$CTL" run devapp > dev.out 2>&1
check "ask: no opens the installed one" 'grep -q "Reinstall it?" dev.out && grep -q "says third" dev.out'
python3 answer.py y "$CTL" run devapp > dev.out 2>&1
check "ask: yes reinstalls" 'grep -q "says fourth" dev.out'
printf '!# dev "reinstall"\n' > menu/project.pz
printf 'console.log("svc one");\nwhile (true) { await wait(1); }\n' > menu/devsvc.pz
d install menu/devsvc.pz --yes > /dev/null 2>&1
sed -i s/one/two/ menu/devsvc.pz; d reload devsvc > dev.out 2>&1
check "reload of a daemon script" 'grep -q "Reinstalled devsvc" dev.out && wait_text "d logs devsvc" "svc two"'
rm menu/project.pz; d install menu/devsvc.pz --yes > /dev/null 2>&1
check "without !# dev nothing is kept" '[ ! -e data/share/kintsugi/dev/devsvc.json ]'
d remove devapp --yes > /dev/null 2>&1
check "remove deletes the hashes" '[ ! -e $record ]'

echo "Serial of the tokens"
serial=$(cat data/serial); echo "not a number" > data/serial
d install counter.pz --yes > serial.out 2>&1; r=$?
check "a damaged serial is an error, it does not start again" '[ $r -ne 0 ] && [ "$(cat data/serial)" = "not a number" ]'
echo "$serial" > data/serial
d install counter.pz --yes > /dev/null 2>&1; r=$?
check "with the serial back it installs" '[ $r -eq 0 ] && [ "$(cat data/serial)" -gt "$serial" ]'

echo "Remote tokens"
d remote add phone --allow "state.read home.*" --yes > remote.out 2>&1; r=$?
check "add" '[ $r -eq 0 ] && grep -q "Copy the token now" remote.out'
check "list" 'd remote list | grep -q "phone"'
check "remove" 'd remote remove phone --yes > /dev/null 2>&1 && ! d remote list | grep -q "^phone"'
d remote add x --allow "fs.read /" --yes > /dev/null 2>&1; r=$?
check "a bad permission gives 1" '[ $r -eq 1 ]'

echo "Remove"
d remove counter --yes > /dev/null 2>&1; r=$?
check "remove gives 0" '[ $r -eq 0 ] && [ ! -f data/scripts/counter.token ]'
check "shutdown" 'd shutdown | grep -q "The daemon is stopping"'

if [ $fails -ne 0 ]; then
    echo "--- daemon.out"; tail -n 30 daemon.out
    echo "demonio: $fails checks failed"; exit 1
fi
echo "demonio: all good"
