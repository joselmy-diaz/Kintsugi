#!/bin/sh
# Ver programas .pz en el navegador, compilados con este Kintsugi: llama a
# kintsugi-web (KintsugiWed/host, otro proyecto) con este kintsugictl.
#
#   tests/web/serve.sh                      # los ejemplos de interfaces de Trama
#   tests/web/serve.sh app.pz carpeta/      # los que se den: http://127.0.0.1:8090/app
#   tests/web/serve.sh app.pz --open        # y abre el navegador (más, con --help)
#
# Variables:
#   KINTSUGI_WEB   carpeta de KintsugiWed (~/Desktop/KintsugiProjects/KintsugiWed)
#   CTL            kintsugictl (el primero de out/build/{release,debug-asan,debug-tsan})
#   PORT           puerto (8090)
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WEB=${KINTSUGI_WEB:-$HOME/Desktop/KintsugiProjects/KintsugiWed}
CTL=${CTL:-}
if [ -z "$CTL" ]; then
    for preset in release debug-asan debug-tsan; do
        if [ -x "$ROOT/out/build/$preset/kintsugictl" ]; then CTL=$ROOT/out/build/$preset/kintsugictl; break; fi
    done
fi
[ -n "$CTL" ] && [ -x "$CTL" ] || { echo "No kintsugictl: build Kintsugi first (cmake --build --preset release)" >&2; exit 1; }
HOST=
for preset in release debug-asan debug-tsan; do
    if [ -x "$WEB/out/build/$preset/host/kintsugi-web" ]; then HOST=$WEB/out/build/$preset/host/kintsugi-web; break; fi
done
[ -n "$HOST" ] || { echo "No kintsugi-web in $WEB: build it first (cmake --preset release && cmake --build --preset release --target kintsugi-web), or set KINTSUGI_WEB" >&2; exit 1; }
# No es una prueba: con Ctrl+C a medias, lo que el servidor no liberó solo estorba.
export ASAN_OPTIONS="${ASAN_OPTIONS:-}:detect_leaks=0"
[ $# -eq 0 ] && set -- "$HOME/Desktop/KintsugiProjects/Trama/examples/interfaces"
exec "$HOST" --kintsugictl "$CTL" --port "${PORT:-8090}" "$@"
