#!/bin/sh
# kintsugictl module: aceptar carpetas, contestar llamadas y no salir de ellas.
# uso: run.sh <kintsugictl> [libPLUGIN.so MÓDULO]
set -u
CTL=$1
TMP=$(mktemp -d "${TMPDIR:-/tmp}/kintsugi-modules.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
export HOME="$TMP/home" XDG_CONFIG_HOME="$TMP/home/.config" XDG_RUNTIME_DIR="$TMP/run"
mkdir -p "$HOME/Photos/sub" "$HOME/Up" "$TMP/run" "$TMP/app"; chmod 700 "$TMP/run"
printf 'hola' > "$HOME/Photos/a.txt"; printf 'secret' > "$HOME/secret.txt"
ln -s "$HOME/secret.txt" "$HOME/Photos/link.txt"
fails=0
fail() { echo "FAIL $1"; sed 's/^/    /' "$TMP/out"; fails=1; }
has() { grep -qF -- "$1" "$TMP/out" || fail "$2: no \"$1\""; }
hasnt() { ! grep -qF -- "$1" "$TMP/out" || fail "$2: \"$1\" is there"; }

cat > "$TMP/app/photos.pz" <<'P'
!# module
!# export list, read, copy, add, part, count, total, boom, env_of, sneak, remove, info, real, move, temp, secret, clear
!# permission files.read "~/Photos"
!# permission files.write "~/Up"
!# import "fs"
!# import "./names.pz" in names
var total = 7;
var calls = 0;
function list() { return fs.list("~/Photos").map(e => e.name); }
function read(path) { return fs.read(path); }
function copy(from, to) { return fs.copy(from, to); }
function add(path, text) { return fs.append_base64(path, text); }
function part(path, from, size) { return fs.read_base64(path, from, size); }
function remove(path) { return fs.remove(path); }
function info(path) { var i = fs.info(path); return i == null ? "nothing" : [i.size, i.dir, i.link]; }
function real(path) { return fs.real(path) ?? "nothing"; }
function move(from, to) { return fs.rename(from, to); }
function temp() { return fs.temp_dir() ?? "nothing"; }
function secret(path) { return fs.write(path, "x", {mode: 384}); }
function clear(path) { return fs.remove_all(path) ?? "refused"; }
function count() { calls += 1; return names.label(calls); }
function boom() { throw "no such photo"; }
function env_of(n) { return env(n); }
function sneak() { var f = ffi; return f == null; }
P
printf '!# export label\nfunction label(n) { return "call " + n; }\n' > "$TMP/app/names.pz"
M="$TMP/app/photos.pz"
# Delante de cada llamada, de qué app es y la sesión ($S) de quien llama.
S=
serve() { sed "s|^|{\"app\":\"/app\",\"session\":\"$S\"}\t|" | timeout 60 "$CTL" module serve "$M" --mark '@' "$@" > "$TMP/out" 2>&1; }

# Sin aceptar no se ejecuta, y sin terminal no se acepta solo.
echo '{"name":"list","args":[]}' | serve; [ $? -eq 3 ] || fail "not allowed yet"
has 'is not allowed yet. Run: kintsugictl module allow' "not allowed yet"
"$CTL" module allow "$M" < /dev/null > "$TMP/out" 2>&1 && fail "allowed without an answer"
has "read           $HOME/Photos" "what it asks for"
answer() { python3 "$(dirname "$0")/../demonio/answer.py" "$1" "$CTL" module allow "$M" > "$TMP/out" 2>&1; }
answer n; has "Not allowed." "answering no"
serve < /dev/null; [ $? -eq 3 ] || fail "answering no allows it"
answer YES; has "allowed" "answering yes"; hasnt "Not allowed" "answering yes"
serve < /dev/null; has '@{"ready":true}' "answering yes in a terminal"
"$CTL" module forget "$M" > "$TMP/out" 2>&1
"$CTL" module allow "$M" --yes > "$TMP/out" 2>&1 || fail "allow --yes"
[ "$(stat -c %a "$HOME/.config/kintsugi/modules.json")" != "" ] || fail "where it is kept"

serve <<Q
{"name":"list","args":[]}
{"name":"read","args":["~/Photos/a.txt"]}
{"name":"total"}
{"name":"count","args":[]}
{"name":"count","args":[]}
{"name":"boom","args":[]}
{"name":"calls"}
{"name":"total","args":[]}
{"name":"add","args":["~/Up/b.bin","AAH/"]}
{"name":"add","args":["~/Up/b.bin","aG9sYQ=="]}
{"name":"part","args":["~/Up/b.bin",2,3]}
{"name":"copy","args":["~/Photos/a.txt","~/Up/a.txt"]}
{"name":"remove","args":["~/Up/a.txt"]}
not json
Q
cat > "$TMP/want" <<'W'
@{"ready":true}
@{"value":["a.txt","link.txt","sub"]}
@{"value":"hola"}
@{"value":7}
@{"value":"call 1"}
@{"value":"call 2"}
@{"thrown":"no such photo"}
@{"thrown":"the module does not export calls"}
@{"thrown":"total is not a function"}
@{"value":true}
@{"value":true}
@{"value":"/2hv"}
@{"value":true}
@{"value":true}
W
grep '^@' "$TMP/out" | head -14 | cmp -s - "$TMP/want" || fail "the answers"
[ "$(od -An -tx1 "$HOME/Up/b.bin" | tr -d ' \n')" = 0001ff686f6c61 ] || fail "the bytes that were written"

# No sale de sus carpetas: ni por nombre, ni con .., ni por un enlace, ni escribiendo donde solo lee.
serve <<Q
{"name":"read","args":["$HOME/secret.txt"]}
{"name":"read","args":["~/Photos/../secret.txt"]}
{"name":"read","args":["~/Photos/link.txt"]}
{"name":"read","args":["/etc/passwd"]}
{"name":"read","args":["$TMP/app/photos.pz"]}
{"name":"copy","args":["$HOME/secret.txt","~/Up/s.txt"]}
{"name":"copy","args":["~/Photos/a.txt","~/Photos/new.txt"]}
{"name":"remove","args":["~/Photos/a.txt"]}
{"name":"remove","args":["$HOME/.config/kintsugi/modules.json"]}
{"name":"add","args":["$HOME/.bashrc","AAAA"]}
{"name":"sneak","args":[]}
Q
hasnt secret "files of others"; hasnt root: "/etc/passwd"
[ "$(grep -c '^@{"value":false}' "$TMP/out")" -ge 4 ] || fail "writes outside"
[ -f "$HOME/Photos/a.txt" ] && [ ! -e "$HOME/Photos/new.txt" ] && [ ! -e "$HOME/.bashrc" ] && [ ! -s "$HOME/Up/s.txt" ] || fail "something was changed outside"
has "'ffi' is not defined" "ffi without importing it"

# Las que no lee Landlock (info, real) tampoco cuentan nada de fuera, ni por un enlace;
# mover, vaciar y cambiar permisos, solo donde escribe.
ln -s "$HOME/Photos/a.txt" "$HOME/Photos/inside.txt"; ln -s nowhere "$HOME/Photos/broken.txt"
mkdir -p "$HOME/Up/old/sub" "$HOME/Other/sub"; printf x > "$HOME/Up/old/sub/x"; ln -s "$HOME/Other" "$HOME/Up/old/out"
printf 'x' > "$HOME/Other/x"; chmod 644 "$HOME/Other/x"; ln -s "$HOME/Other/x" "$HOME/Up/theirs"
serve <<Q
{"name":"info","args":["~/Photos/a.txt"]}
{"name":"info","args":["~/Photos"]}
{"name":"info","args":["~/Photos/inside.txt"]}
{"name":"info","args":["~/Photos/link.txt"]}
{"name":"info","args":["~/Photos/broken.txt"]}
{"name":"info","args":["$HOME/secret.txt"]}
{"name":"info","args":["~/Photos/../secret.txt"]}
{"name":"info","args":["~"]}
{"name":"info","args":["/etc/passwd"]}
{"name":"real","args":["~/Photos/inside.txt"]}
{"name":"real","args":["~/Photos/link.txt"]}
{"name":"real","args":["$HOME/secret.txt"]}
{"name":"temp","args":[]}
{"name":"move","args":["$HOME/secret.txt","~/Up/s"]}
{"name":"move","args":["~/Photos/a.txt","~/Up/a.txt"]}
{"name":"move","args":["~/Up/b.bin","$HOME/b.bin"]}
{"name":"secret","args":["~/Up/theirs"]}
{"name":"clear","args":["~/Other"]}
{"name":"clear","args":["~/Photos/sub"]}
{"name":"move","args":["~/Up/b.bin","~/Up/c.bin"]}
{"name":"clear","args":["~/Up/old"]}
{"name":"clear","args":["~/Up"]}
{"name":"secret","args":["~/Up/mine"]}
Q
cat > "$TMP/want" <<W
@{"ready":true}
@{"value":[4,false,false]}
@{"value":[0,true,false]}
@{"value":[4,false,true]}
@{"value":[0,false,true]}
@{"value":[0,false,true]}
@{"value":"nothing"}
@{"value":"nothing"}
@{"value":"nothing"}
@{"value":"nothing"}
@{"value":"$HOME/Photos/a.txt"}
@{"value":"nothing"}
@{"value":"nothing"}
@{"value":"nothing"}
@{"value":false}
@{"value":false}
@{"value":false}
@{"value":false}
@{"value":false}
@{"value":false}
@{"value":true}
@{"value":true}
@{"value":false}
@{"value":true}
W
grep '^@' "$TMP/out" | cmp -s - "$TMP/want" || fail "info, real, rename, temp_dir, write with mode and remove_all"
[ -f "$HOME/Other/x" ] && [ -d "$HOME/Other/sub" ] && [ -d "$HOME/Photos/sub" ] && [ -f "$HOME/Photos/a.txt" ] && [ ! -e "$HOME/b.bin" ] || fail "something was moved or deleted outside"
[ "$(stat -c %a "$HOME/Other/x")" = 644 ] && [ "$(cat "$HOME/Other/x")" = x ] || fail "a file outside was changed"
[ "$(stat -c %a "$HOME/Up/mine")" = 600 ] || fail "write with mode"

# Pedir más carpetas después: hay que aceptarlas otra vez.
mkdir "$HOME/Music"; sed -i 's|^!# import "fs"|!# permission files.read "~/Music"\n&|' "$M"
serve < /dev/null; [ $? -eq 3 ] || fail "asking for more"
"$CTL" module list > "$TMP/out" 2>&1; has "$M" list
"$CTL" module forget "$M" > "$TMP/out" 2>&1 || fail forget
grep -q photos "$HOME/.config/kintsugi/modules.json" && fail "forget keeps it"

# Qué módulos usa un programa.
printf '!# connect "./photos.pz" in photos\nconsole.log(photos.total);\n' > "$TMP/app/app.pz"
"$CTL" module of "$TMP/app/app.pz" > "$TMP/out" 2>&1 || fail of
has 'module photos' of; has 'accepted no' of; has "source $TMP/app/names.pz" "its files"; has "write $HOME/Up" of

# En una ventana o un script de aquí, el módulo va dentro: sin permisos ni demonio.
"$CTL" "$TMP/app/app.pz" > "$TMP/out" 2>&1 || fail "in a script"
[ "$(cat "$TMP/out")" = 7 ] || fail "in a script"

# Un módulo del equipo no tiene límites, y se acepta aparte.
printf '!# module\n!# export read, id\n!# permission computer\n!# import "fs"\n!# import "ffi"\nfunction read(p) { return fs.read(p); }\nfunction id() { return ffi != null; }\n' > "$TMP/app/pc.pz"
M="$TMP/app/pc.pz"
serve < /dev/null; [ $? -eq 3 ] || fail "a computer module not allowed yet"
"$CTL" module allow "$M" --yes > "$TMP/out" 2>&1 || fail "allow a computer module"
has "without limits" "what a computer module can do"
printf '{"name":"read","args":["%s/secret.txt"]}\n{"name":"id","args":[]}\n' "$HOME" | serve
has '@{"value":"secret"}' "a computer module"; has '@{"value":true}' "its plugins"
printf '!# connect "./pc.pz" in pc\nconsole.log(pc.id());\n' > "$TMP/app/app2.pz"
"$CTL" module of "$TMP/app/app2.pz" > "$TMP/out" 2>&1; has 'computer yes' "of a computer module"; has 'accepted yes' "of a computer module"
[ "$("$CTL" "$TMP/app/app2.pz" 2>&1)" = true ] || fail "a computer module in a script"
# Uno de carpetas que pasa a pedir el equipo: otra vez.
sed -i 's|^!# permission computer|!# permission files.read "~/Photos"|; s|^!# import "ffi"||; s|return ffi != null|return 1|' "$M"
"$CTL" module forget "$M" > /dev/null 2>&1; "$CTL" module allow "$M" --yes > /dev/null 2>&1
sed -i 's|^!# permission files.*|!# permission computer|' "$M"
serve < /dev/null; [ $? -eq 3 ] || fail "from folders to the computer"

# Lo que no se admite.
no() { printf '!# module\n!# export f\n%s\nfunction f() {}\n' "$1" > "$TMP/app/bad.pz"; "$CTL" module allow "$TMP/app/bad.pz" --yes > "$TMP/out" 2>&1 && fail "admitted: $1"; has "$2" "$1"; }
no '!# permission files.read "~"' 'needs a folder inside your home'
no '!# permission files.write "/"' 'needs a folder inside your home'
no '!# permission files.read "~/Photos/../.ssh"' 'needs a folder inside your home'
no '!# permission state.read "x"' 'only for modules installed in the daemon'
no '!# import "ffi"' 'the module "ffi" does not exist in a module'

# Un plugin que dice que vale en uno de estos (confined yes); el núcleo lo limita a las mismas carpetas.
FIRST=${2:-}
if [ -n "$FIRST" ]; then
    mkdir -p "$TMP/plugins"; cp "$FIRST" "$TMP/plugins/libfirst.so"
    printf '!# module\n!# export f\n!# permission files.read "~/Photos"\n!# import "NAME"\nfunction f() { return NAME != null; }\n' | sed "s/NAME/$3/g" > "$TMP/app/limited.pz"
    with() { printf 'module %s\n%s\n' "$NAME" "$1" > "$TMP/plugins/first.plugin"; KINTSUGI_PLUGIN_PATH="$TMP/plugins" "$CTL" module allow "$TMP/app/limited.pz" --yes > "$TMP/out" 2>&1; }
    NAME=$3
    for line in "" "confined no"; do
        with "$line" && fail "allowed with '$line'"
        has "the module \"$NAME\" does not exist in a module" "with '$line'"
    done
    with "confined maybe" && fail "confined maybe"; has '"confined" is yes or no' "confined maybe"
    with "confined yes" || { cat "$TMP/out"; fail "confined yes"; }
    M="$TMP/app/limited.pz"
    echo '{"name":"f","args":[]}' | KINTSUGI_PLUGIN_PATH="$TMP/plugins" serve; has '@{"value":true}' "a plugin with confined yes"
fi

# Cuentas: quién puede llamar, y lo de cada uno. Lo mismo servido y dentro de un programa.
M="$TMP/app/notes.pz"
cat > "$M" <<'P'
!# module
!# export who, join, enter, leave, odd for everyone
!# export mine, broken for users   // los demás, no
!# export free
!# import "accounts"
function who() { return accounts.user(); }
function join(name, password) { return accounts.create(name, password); }
function enter(name, password) { return accounts.login(name, password); }
function leave() { return accounts.logout(); }
function mine() { return "of " + accounts.user(); }
function broken() { var nothing = null; return nothing.x(); }
function odd() { throw {code: 7}; }
function free() { return 1; }
P
sessions="$HOME/.local/share/kintsugi/accounts/app/sessions.json"
serve <<'Q'
{"name":"mine","args":[]}
{"name":"join","args":["../x","long enough"]}
{"name":"join","args":["Ana","short"]}
{"name":"join","args":["Ana","long enough"]}
{"name":"join","args":["ana","long enough"]}
{"name":"enter","args":["ana","not that one"]}
{"name":"enter","args":["nobody","long enough"]}
{"name":"odd","args":[]}
{"name":"free","args":[]}
Q
cat > "$TMP/want" <<'W'
@{"ready":true}
@{"thrown":"Log in first"}
@{"thrown":"A name has from 1 to 40 letters, numbers, - or _, and starts with a letter or a number"}
@{"thrown":"A password has from 8 to 200 characters"}
@{"value":true}
@{"thrown":"That name is taken"}
@{"value":false}
@{"value":false}
@{"thrown":{"code":7}}
@{"value":1}
W
grep '^@' "$TMP/out" | cmp -s - "$TMP/want" || fail "accounts"
echo '{"name":"enter","args":["ANA","long enough"]}' | serve
S=$(sed -n 's/^@session \([0-9a-f]\{64\}\) {"value":true}$/\1/p' "$TMP/out"); [ -n "$S" ] || fail "a session"
[ "$(stat -c %a "$sessions" "${sessions%sessions.json}users.json" | sort -u)" = 600 ] || fail "who can read the accounts"
grep -q 'long enough' "${sessions%sessions.json}users.json" && fail "the password is kept"
printf '{"name":"who","args":[]}\n{"name":"mine","args":[]}\n{"name":"broken","args":[]}\n' | serve
has '@{"value":"ana"}' "the session, in another process"; has '@{"value":"of ana"}' "for users"; has "@{\"error\":\"'nothing' is null" "an error of the module"
echo '{"name":"broken","args":[]}' | serve --public
has '@{"error":"The server failed"}' "an error in a public site"; has "notes.pz:11" "the error stays here"
old=$S; echo '{"name":"leave","args":[]}' | serve; has '@session  {"value":true}' "log out"
S=$old; echo '{"name":"who","args":[]}' | serve; hasnt ana "a closed session"
S=0123; echo '{"name":"mine","args":[]}' | serve; has 'Log in first' "an invented session"
S=; for i in 1 2 3 4 5; do echo '{"name":"enter","args":["ana","not that one"]}'; done > "$TMP/calls"; echo '{"name":"enter","args":["ana","long enough"]}' >> "$TMP/calls"
serve < "$TMP/calls"; hasnt session "after five wrong passwords"

cat > "$TMP/app/use.pz" <<'P'
!# connect "./notes.pz" in notes
function t(f) { try { return f(); } catch (e) { return e.message ?? e; } }
console.log(t(() => notes.mine()), t(() => notes.enter("bob", "long enough")), t(() => notes.join("bob", "long enough")));
console.log(t(() => notes.enter("bob", "long enough")), notes.mine(), notes.who(), t(() => notes.odd()), t(() => notes.broken()));
notes.leave();
console.log(notes.who() == null, t(() => notes.mine()));
console.log(kept.save("x"), kept.read());   // su carpeta la crea quien lo pone en marcha
P
printf '!# module\n!# export save, read\n!# permission files.write "./made/here"\n!# import "fs"\nfunction save(t) { return fs.write("./made/here/t", t); }\nfunction read() { return fs.read("./made/here/t"); }\n' > "$TMP/app/kept.pz"
sed -i '1a !# connect "./kept.pz" in kept' "$TMP/app/use.pz"
"$CTL" "$TMP/app/use.pz" > "$TMP/out" 2>&1 || fail "accounts in a script"
cat > "$TMP/want" <<'W'
Log in first false true
true of bob bob {code: 7} 'nothing' is null, so it has no method 'x' (check where 'nothing' got its value)
true Log in first
true x
W
cmp -s "$TMP/out" "$TMP/want" || fail "accounts in a script"
"$CTL" module of "$TMP/app/use.pz" > "$TMP/out" 2>&1; has 'open free' "what does not say who can call it"; hasnt 'open mine' "for users"

# Lo que está mal escrito, y lo que en el navegador no podría esperar.
build() { printf '%s\n' "$1" > "$TMP/app/w.pz"; "$CTL" -i -o "$TMP/w.kbc" "$TMP/app/w.pz" > "$TMP/out" 2>&1; }
wrong() { build "$2" && fail "compiled: $2"; has "$1" "$2"; }
right() { build "$1" || fail "$1"; }
wrong 'for everyone  or  for users' '!# export f for friends
function f() {}'
wrong 'for everyone  or  for users' '!# export f for
function f() {}'
wrong 'is only for modules' '!# import "accounts"
console.log(accounts.user());'
C='!# connect "./notes.pz" in notes
'
for bad in '[1].map(x => notes.free());' '[1].filter(x => { if (x) { return notes.free() == x; } return false; });' '[1].forEach(function (x) { notes.free(); });' \
    'var a = [1].sort((a, b) => [a].map(y => notes.free()));'; do
    wrong 'cannot wait while drawing or inside map' "$C$bad"
    export KINTSUGI_PLACE="the browser: http"
    wrong 'cannot wait while drawing or inside map' "$C$bad"
    unset KINTSUGI_PLACE
done
right "$C"'var f = x => { return x; };
notes.free();
var g = [1].concat(notes.free()).map(x => x);
var o = {f: () => notes.free(), g: [() => notes.free()]};
function h() { [1, 2].map(x => x); for (i in 3) { if (i) { notes.free(); } } return [notes.free()]; }
for (x in [1].map(x => x)) { notes.free(); }'
printf '!# module\n!# export n for users\nvar n = 1;\n' > "$TMP/app/v.pz"
wrong 'only a function can say who calls it' '!# connect "./v.pz" in v
console.log(v.n);'

# Un archivo importado puede llamar a lo suyo como el que lo importa lo llama a él.
printf 'function total(list) { var util = 0; for (x in list) { util += x; } return util; }\n' > "$TMP/app/util.pz"
printf '!# import "./util.pz" in util\nconsole.log(util.total([1, 2]));\n' > "$TMP/app/w.pz"
[ "$("$CTL" "$TMP/app/w.pz" 2>&1)" = 3 ] || fail "a name of an imported file"
[ -z "$(ls "$TMP/run")" ] || fail "temporary files were left"
exit $fails
