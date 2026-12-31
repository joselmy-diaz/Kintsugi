#!/bin/bash
# Instrucciones y ciclos de kintsugiVm con cada programa de este directorio,
# con los contadores de la CPU (perf_event_open): como instrucciones.sh pero
# sin valgrind y a velocidad normal. Los ciclos casi no dependen de la
# frecuencia (batería o enchufado), al contrario que los milisegundos.
#
#   tests/rendimiento/ciclos.sh                              # out/build/release
#   tests/rendimiento/ciclos.sh out/build/release out/build/release-pgo
#   FILTRO=arreglos CPU=2 REPS=5 tests/rendimiento/ciclos.sh ...
#
# Columnas: millones de instrucciones y de ciclos (mediana de REPS), en el
# núcleo CPU (en una CPU híbrida, uno de los rápidos: /sys/devices/cpu_core/cpus).
# Necesita perf_event_paranoid <= 2 (lo normal) y cc.
set -u
RAIZ="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$RAIZ/tests/rendimiento"
FILTRO="${FILTRO:-}"
REPS="${REPS:-5}"
if [ -z "${CPU:-}" ]; then
    CPU=0
    [ -r /sys/devices/cpu_core/cpus ] && CPU="$(cut -d- -f1 /sys/devices/cpu_core/cpus | cut -d, -f1)"
fi
[ $# -eq 0 ] && set -- "$RAIZ/out/build/release"
builds=()
for b in "$@"; do builds+=("$(cd "$b" && pwd)") || exit 2; done
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cc -O2 -o "$WORK/contar" "$SRC/contar.c" || exit 2
"$WORK/contar" true >/dev/null || { echo "Los contadores de la CPU no están disponibles (perf_event_paranoid)"; exit 2; }
export VM_LOG_LEVEL=ERROR
medio=$(( (REPS + 1) / 2 ))

printf "%-14s" programa
for b in "${builds[@]}"; do printf "%28s" "$(basename "$b") instr / ciclos"; done
echo
for pz in "$SRC"/*.pz; do
    p="$(basename "$pz" .pz)"
    [ -n "$FILTRO" ] && [[ "$p" != *"$FILTRO"* ]] && continue
    printf "%-14s" "$p"
    for b in "${builds[@]}"; do
        kbc="$WORK/$(basename "$b")-$p.kbc"
        if ! "$b/kintsugictl" -i "$pz" -o "$kbc" >/dev/null 2>&1; then printf "%28s" "-"; continue; fi
        (cd "$SRC" && for _ in $(seq "$REPS"); do taskset -c "$CPU" "$WORK/contar" "$b/kit/vm/kintsugiVm" "$kbc"; done) |
            sort -k2 -n | sed -n "${medio}p" | awk '{printf "%15.0f %12.0f", $1 / 1e6, $2 / 1e6}'
    done
    echo
done
