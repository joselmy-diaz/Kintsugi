#!/bin/sh
# fs.info, real, rename, temp_dir, write con {mode} y remove_all. Lo que un script
# no puede preparar (enlaces, tuberías, permisos, discos) lo hace esto, y mira el
# resultado por fuera. uso: run.sh <kintsugictl> <dir-de-este-script>
#
# remove_all solo se llama con rutas de la carpeta temporal, también para lo que
# tiene que negarse a borrar: si fallara la protección, no se perdería nada. La
# carpeta personal es una de mentira ($TMP/home). Con "/" no se prueba.
set -u
CTL=$1
SRC=$2
TMP=$(mktemp -d "${TMPDIR:-/tmp}/kintsugi-fs.XXXXXX") || exit 1
TMP=$(cd "$TMP" && pwd -P) || exit 1
OTHER=
trap 'chmod -R u+rwx "$TMP" 2>/dev/null; rm -rf "$TMP" ${OTHER:+"$OTHER"}' EXIT
export HOME="$TMP/home" FS_TEST_HOME="$TMP/home"
fails=0
fail() { echo "FAIL $1"; fails=1; }
mode() { [ "$(stat -c %a "$1")" = "$2" ] || fail "$1 has the mode $(stat -c %a "$1"), not $2"; }

mkdir -p "$TMP/home/keep" "$TMP/work/tree/a/b" "$TMP/work/outside" "$TMP/work/my tmp" "$TMP/work/locked/in"
cp "$SRC/manage_test.pz" "$TMP/work/"
cd "$TMP/work" || exit 1
printf 12345 > file.txt; chmod 640 file.txt; printf 'x' > 'año nuevo.txt'
ln -s file.txt link; ln -s nowhere broken; ln -s loop loop; ln -s tree dirlink
printf keep > outside/keep.txt; printf open > open.txt; chmod 666 open.txt; mkfifo pipe
printf private > theirs.txt; ln -s theirs.txt tolink; chmod 644 theirs.txt
# Una carpeta con enlaces hacia fuera, a un archivo, a una carpeta, rotos y a sí misma.
printf 1 > tree/a/1; printf 2 > 'tree/a/b/ñ 2'; printf 3 > tree/.hidden
ln -s ../../outside tree/a/out; ln -s ../outside/keep.txt tree/keep; ln -s no tree/broken; ln -s . tree/a/self
mkfifo tree/pipe; mkdir tree/empty; mkdir tree/shut; chmod 000 tree/shut
mkdir many; i=0; while [ $i -lt 400 ]; do : > "many/f$i"; [ $((i % 4)) = 0 ] && mkdir -p "many/d$i/x"; i=$((i + 1)); done
# Más honda que los archivos que se pueden abrir a la vez y que PATH_MAX.
steps=$(printf 'ddd/%.0s' $(seq 900))
(mkdir deep && cd deep && mkdir -p "$steps" && cd "$steps" && mkdir -p "$steps") || fail "could not prepare deep"
chmod 500 locked
ln -s "$TMP/home" "$TMP/homelink"
# Otro sistema de archivos, si lo hay a mano.
if [ -w /dev/shm ] && [ "$(stat -c %d /dev/shm)" != "$(stat -c %d "$TMP")" ]; then OTHER=$(mktemp -d /dev/shm/kintsugi-fs.XXXXXX); fi

(umask 000; ulimit -n 256; TMPDIR="$TMP/work/my tmp" FS_OTHER="$OTHER" "$CTL" manage_test.pz) > "$TMP/out" 2>&1 || fail "the script"
grep -A5 '^FAIL\|Sanitizer' "$TMP/out"
[ "$(grep -c '^ok ' "$TMP/out")" = "$(grep -c '^t\.test(' manage_test.pz)" ] || { fail "not every test passed"; tail -n 20 "$TMP/out"; }

[ "$(cat outside/keep.txt)" = keep ] || fail "a link was followed"
[ -d "$TMP/home/keep" ] || fail "the home folder was deleted"
[ -L "$TMP/homelink" ] || fail "the link to the home folder was deleted"
[ -d locked/in ] || fail "something was deleted without permission"
mode secret.txt 600; mode shared.txt 666; mode open.txt 600; mode theirs.txt 600; mode readonly.txt 400
[ "$(cat open.txt)" = new ] || fail "the file that already existed"
[ -L tolink ] || fail "the link was replaced"
for d in "my tmp"/*; do mode "$d" 700; done

# Una carpeta personal que es un enlace: ni el enlace ni la de verdad.
printf '!# import "fs"\nfor (p in ["~", "~/", "../home", "../homelink"]) { console.log(fs.remove_all(p) == null ? "refused" : "deleted"); }\n' > home.pz
[ "$(HOME="$TMP/homelink" "$CTL" home.pz 2>/dev/null | grep -cx refused)" = 4 ] || fail "a home folder that is a link"
[ -L "$TMP/homelink" ] && [ -d "$TMP/home/keep" ] || fail "a home folder that is a link was deleted"

# Un disco montado dentro no se vacía (donde se puede montar sin ser root).
mkdir -p disk/in/mounted
printf '!# import "fs"\nconsole.log(fs.remove_all("disk/in/mounted"), fs.remove_all("disk"), fs.exists("disk/in/mounted/data"));\n' > mount.pz
if unshare -rm true 2>/dev/null; then
    said=$(unshare -rm sh -c 'mount -t tmpfs none disk/in/mounted && : > disk/in/mounted/data && "$1" mount.pz 2>/dev/null' sh "$CTL" | tail -n 1)
    [ "$said" = "false false true" ] || fail "a mounted disk: $said"
else
    echo "(without unshare: the mounted disk was not tried)"
fi
exit $fails
