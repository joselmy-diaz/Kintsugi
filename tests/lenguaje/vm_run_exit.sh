#!/bin/sh
# vm.run con un programa que cierra su salida y sigue: las demás esperas no se paran, y
# su código es el de verdad. Y sin poder saberlo (SIGCHLD ignorada), no es un acierto.
# uso: vm_run_exit.sh <kintsugictl>
ctl=$1
dir=$(mktemp -d); trap 'rm -rf "$dir"' EXIT
cd "$dir" || exit 1
printf '#!/bin/sh\necho hi\nexec > /dev/null 2>&1\nsleep ${SLOW:-2}\nexit 7\n' > slow; chmod +x slow
cat > quiet.pz <<'PZ'
!# import "vm"
var t = now();
var w = vm.run("");
await wait(0.6);        // el programa ya cerró su salida
await wait(0.1);
console.log("others go on", now() - t < 1.6);
var r = await w;
console.log(r.ok, r.code, r.timed_out, r.output.trim());
r = await vm.run("", {timeout: 1});
console.log(r.ok, r.timed_out, now() - t < 6);
PZ
cat > unknown.pz <<'PZ'
!# import "vm"
var r = await vm.run("");
console.log(r.ok, r.code);
PZ
export TMPDIR="$dir"
# La ignora python3 y no sh: dash no la deja ignorada.
# Con SIGCHLD ignorada, LSan tampoco puede esperar a su propio proceso: ahí, sin él.
got=$(KINTSUGI_CLI=$dir/slow "$ctl" quiet.pz 2>&1
      SLOW=0 ASAN_OPTIONS="$ASAN_OPTIONS:detect_leaks=0" KINTSUGI_CLI=$dir/slow python3 -c 'import os, signal, sys
signal.signal(signal.SIGCHLD, signal.SIG_IGN); signal.signal(signal.SIGPIPE, signal.SIG_DFL)
os.execv(sys.argv[1], [sys.argv[1], "unknown.pz"])' "$ctl" 2>&1)
want="others go on true
false 7 false hi
false true true
false -1"
[ "$got" = "$want" ] && exit 0
echo "$got"; exit 1
