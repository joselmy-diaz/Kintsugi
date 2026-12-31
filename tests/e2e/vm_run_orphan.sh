#!/bin/sh
# Un programa con un vm.run sin fin muere con SIGKILL: su hijo tiene que
# terminar solo.   vm_run_orphan.sh KINTSUGICTL
ctl=$1
dir=$(mktemp -d)
child=""
trap '[ -n "$child" ] && kill -KILL "$child" 2>/dev/null; rm -rf "$dir"' EXIT
cat > "$dir/parent.pz" <<'PZ'
!# import "vm"
var r = await vm.run("while (true) { }", {timeout: 50});
PZ
cd "$dir" || exit 1
TMPDIR=$dir "$ctl" parent.pz > /dev/null 2>&1 &
parent=$!
for i in $(seq 100); do
    child=$(pgrep -P $parent) && break
    sleep 0.1
done
[ -n "$child" ] || { kill -KILL $parent; echo "vm.run did not start its process"; exit 1; }
sleep 1   # que llegue al bucle
kill -0 "$child" 2>/dev/null || { kill -KILL $parent; echo "the child ended too early"; exit 1; }
kill -KILL $parent
for i in $(seq 50); do
    # Un zombi (Z) sin recoger por init también vale.
    case $(ps -o stat= -p "$child") in ""|Z*) child=""; echo "ok"; exit 0;; esac
    sleep 0.1
done
echo "the vm.run process outlived its parent"
exit 1
