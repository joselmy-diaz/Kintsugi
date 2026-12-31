#!/bin/sh
# uso: null_call.sh <kintsugictl> <carpeta>
out=$(NO_COLOR=1 VM_LOG_LEVEL=ERROR "$1" "$2/null_call.pz" 2>&1); code=$?
got=$(echo "$out" | sed -n 's/.*null_call.pz:\([0-9]*\): \(cannot call null\|null has no method\|'"'"'[a-z]*'"'"' is not defined (no variable or function\|'"'"'nothing'"'"' is null\).*/\1 \2/p')
want="4 cannot call null
5 'missing' is not defined (no variable or function
5 cannot call null
6 'missing' is not defined (no variable or function
7 'missing' is not defined (no variable or function
8 'missing' is not defined (no variable or function
9 'nothing' is null"
[ $code -eq 1 ] && [ "$got" = "$want" ] && exit 0
echo "code $code"; echo "$out"; echo "--- got"; echo "$got"; exit 1
