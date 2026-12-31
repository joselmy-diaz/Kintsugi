#!/bin/bash
# PGO: compila Kintsugi optimizado con un perfil de cómo se ejecuta de verdad.
#
#   tests/rendimiento/pgo.sh             # los tres pasos
#   tests/rendimiento/pgo.sh --profile   # solo el perfil (pasos 1 y 2): lo usa install.sh
#   ctest --preset release-pgo        # pruebas del resultado
#   KINTSUGI_BUILD=out/build/release-pgo tests/rendimiento/medir.sh
#
# 1. Preset pgo-generate: release (con LTO) instrumentado.
# 2. Ejecuta los programas de tests/rendimiento (con kintsugictl, que también
#    compila, y con kintsugiVm) y los de tests/lenguaje, y junta el perfil en
#    out/pgo/kintsugi.profdata con llvm-profdata.
# 3. Preset release-pgo: release con LTO y ese perfil.
#
# El perfil depende del código: después de cambiar el executor (o lo que sea
# caliente) se vuelve a ejecutar. Necesita clang y llvm-profdata.
set -eu
solo_perfil=0
case "${1:-}" in
    "") ;;
    --profile) solo_perfil=1 ;;
    *) echo "uso: $0 [--profile]" >&2; exit 2 ;;
esac
RAIZ="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$RAIZ"
PROFDATA="$(command -v llvm-profdata || true)"
[ -n "$PROFDATA" ] || { echo "Falta llvm-profdata (viene con LLVM/clang)"; exit 2; }

echo "== 1/3: compilar instrumentado (out/build/pgo-generate)"
cmake --preset pgo-generate >/dev/null
# Al compilar ya se ejecuta el kintsugictl instrumentado: ese perfil no se usa.
LLVM_PROFILE_FILE=/dev/null cmake --build --preset pgo-generate >/dev/null

GEN="$RAIZ/out/build/pgo-generate"
ctl="$GEN/kintsugictl"
VM="$GEN/kit/vm/kintsugiVm"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/perfiles"
export LLVM_PROFILE_FILE="$WORK/perfiles/%p-%m.profraw"
export VM_LOG_LEVEL=ERROR SDL_VIDEODRIVER=dummy TRAMA_FRAMES=3

echo "== 2/3: ejecutar los programas de entrenamiento"
# Cada carpeta en una copia (los programas pueden escribir archivos).
entrenar() {
    local src="$1" dir="$WORK/$(basename "$1")"
    cp -r "$src" "$dir"
    for pz in "$dir"/*.pz; do
        (cd "$dir" && timeout 120 "$ctl" "$(basename "$pz")" >/dev/null 2>&1) || true
    done
}
entrenar "$RAIZ/tests/rendimiento"
# La VM sola, como en medir.sh: el executor es lo que más pesa.
for pz in "$WORK/rendimiento"/*.pz; do
    (cd "$WORK/rendimiento" && "$ctl" -i "$pz" -o "$pz.kbc" >/dev/null 2>&1 &&
        timeout 120 "$VM" "$pz.kbc" >/dev/null 2>&1) || true
done
entrenar "$RAIZ/tests/lenguaje"

mkdir -p "$RAIZ/out/pgo"
"$PROFDATA" merge -o "$RAIZ/out/pgo/kintsugi.profdata" "$WORK"/perfiles/*.profraw
echo "   perfil: out/pgo/kintsugi.profdata ($(ls "$WORK"/perfiles/*.profraw | wc -l) ejecuciones)"

[ $solo_perfil = 0 ] || exit 0

echo "== 3/3: compilar con el perfil (out/build/release-pgo)"
# Ninja no sabe que los objetos dependen del perfil: se compila todo otra vez.
cmake --preset release-pgo >/dev/null
cmake --build --preset release-pgo --clean-first >/dev/null
echo "Hecho: out/build/release-pgo"
