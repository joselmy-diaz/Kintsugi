#!/bin/bash
# Prueba diferencial intérprete / JIT (docs/implementation/jit.md, fase 0).
#
# Ejecuta cada .pz de las carpetas dadas dos veces, con KINTSUGI_JIT=off y
# con KINTSUGI_JIT=always, cada vez en una copia limpia de su carpeta (los
# scripts pueden escribir archivos), y compara la salida y el código de
# salida. El intérprete es la referencia: el JIT debe dar lo mismo.
# Con always cada bucle va en código máquina desde la primera vuelta
# (src/jit/jit.c); los casos de borde están en tests/jit/casos.pz.
#
# uso: run_diff.sh <kintsugictl> <carpeta>...
set -u
ctl="$1"; shift
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
export VM_LOG_LEVEL=WARN
# Sin colores ni líneas que cambian entre ejecuciones (tiempos, direcciones).
# Y la carpeta de cada modo (N.off.run / N.jit.run) sale en algún aviso.
limpiar() { sed 's/[0-9]\+\.\(off\|jit\)\.run/RUN/g; s/\x1b\[[0-9;]*m//g; s/0x[0-9a-fA-F]\{6,\}/0x…/g; s/[0-9.]\+ \?ms\b/N ms/g'; }

# ejecutar <modo> <carpeta> <script> <salida>
ejecutar() {
    local modo="$1" src="$2" nombre="$3" out="$4" dir="$4.run"
    mkdir -p "$dir"; cp -r "$src"/. "$dir/"
    (cd "$dir" && KINTSUGI_JIT="$modo" timeout 120 "$ctl" "$nombre" > out.txt 2>&1; echo "exit: $?" >> out.txt)
    limpiar < "$dir/out.txt" > "$out"
    rm -rf "$dir"
}

# comparar <número> <script>: deja en NÚMERO.res lo que haya que decir
# (vacío: iguales) y NÚMERO.fin al acabar.
comparar() {
    local n="$1" pz="$2" src nombre
    src="$(dirname "$pz")"; nombre="$(basename "$pz")"
    ejecutar off "$src" "$nombre" "$WORK/$n.off"
    ejecutar always "$src" "$nombre" "$WORK/$n.jit"
    if ! diff -u --label "off: $pz" --label "always: $pz" "$WORK/$n.off" "$WORK/$n.jit" > "$WORK/$n.res"; then
        echo "FALLO: $pz da otra salida con el JIT" >> "$WORK/$n.res"
    fi
    # Iguales pero caídos los dos no vale: 0 y 1 (errores del script) son
    # las únicas salidas normales.
    if grep -hE "Sanitizer|runtime error:" "$WORK/$n.off" "$WORK/$n.jit" >> "$WORK/$n.res" ||
       ! grep -qE "^exit: [01]$" "$WORK/$n.off"; then
        echo "FALLO: $pz se cae ($(tail -n 1 "$WORK/$n.off"))" >> "$WORK/$n.res"
    fi
    touch "$WORK/$n.fin"
}

# Los programas no dependen entre sí: varios a la vez (JIT_DIFF_JOBS, 4).
jobs_max="${JIT_DIFF_JOBS:-4}"
fallos=0; total=0
for src in "$@"; do
    for pz in "$src"/*.pz; do
        [ -f "$pz" ] || continue
        total=$((total + 1))
        while [ "$(jobs -rp | wc -l)" -ge "$jobs_max" ]; do wait -n; done
        comparar "$total" "$pz" &
    done
done
wait
for ((n = 1; n <= total; n++)); do
    if [ ! -f "$WORK/$n.fin" ]; then
        echo "FALLO: el programa $n no se llegó a comparar"
    elif [ -s "$WORK/$n.res" ]; then
        cat "$WORK/$n.res"
    else
        continue
    fi
    fallos=$((fallos + 1))
done
echo "$((total - fallos))/$total iguales con y sin JIT"
[ "$total" -gt 0 ] || exit 1
exit $fallos
