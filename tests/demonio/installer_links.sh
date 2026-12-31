#!/bin/sh
# kintsugi-installer corre como root: no carga la biblioteca de la VM ni lleva dentro lo que no usa.
# Uso: installer_links.sh kintsugi-installer
set -u
INSTALLER=$1
command -v readelf > /dev/null && command -v nm > /dev/null || { echo "without readelf or nm"; exit 77; }
fails=0
bad() { echo "  MAL  $1"; fails=$((fails + 1)); }
needed=$(readelf -d "$INSTALLER" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p')
echo "$needed" | grep -q "libcrypto" || bad "it signs with libcrypto: is this kintsugi-installer?"
echo "$needed" | grep -q "kintsugi" && bad "it loads the library of the VM: $needed"
symbols=$(nm --defined-only "$INSTALLER" | awk '$2 ~ /[tT]/ {print $3}')
echo "$symbols" | grep -qx "ktoken_firmar" || bad "without symbols: nothing to check"
# El ejecutor y los plugins; y leer JSON o comprobar firmas, que lo hace el demonio.
unused='^(createVm|vm_execute|vm_run|vm_call|vm_stack|kvm_|kfn_|plugin_)'
# Los sanitizers no dejan que el enlazador quite lo que no se usa.
nm "$INSTALLER" | grep -qE '__(asan|tsan)_' || unused="$unused|^(dc_|json_parse|json_write|ktoken_leer)"
extra=$(echo "$symbols" | grep -E "$unused")
[ -z "$extra" ] || bad "it carries what it does not use: $(echo $extra)"
[ $fails -eq 0 ] && echo "ok"
exit $fails
