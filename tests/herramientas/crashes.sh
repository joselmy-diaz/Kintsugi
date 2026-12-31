#!/bin/sh
# Los scripts que ejecutan los .pz de prueba tienen que fallar si kintsugictl
# se cae, aunque no diga ❌: aquí se les da uno falso que solo falla.
# uso: crashes.sh <carpeta tests>
TESTS=$1
TMP=$(mktemp -d "${TMPDIR:-/tmp}/kintsugi-crashes.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
mkdir "$TMP/pz" && echo 'console.log(1);' > "$TMP/pz/one.pz" && echo 1 > "$TMP/pz/one.esperado"
fails=0
# fake NOMBRE SALIDA AVISO: imprime lo esperado, y además AVISO y ese código.
fake() { printf '#!/bin/sh\necho 1\necho "%s" >&2\nexit %s\n' "$3" "$2" > "$TMP/$1"; chmod +x "$TMP/$1"; }
fake good 0 ""
fake killed 139 ""
fake asan 1 "==1==ERROR: AddressSanitizer: heap-use-after-free"
fake tsan 0 "WARNING: ThreadSanitizer: data race"
fake ubsan 0 "x.c:1:2: runtime error: signed integer overflow"
run() {   # GUION KINTSUGICTL
    case $1 in
        examples) sh "$TESTS/lenguaje/run_ejemplos.sh" "$TMP/pz" "$2";;
        language) "$TESTS/lenguaje/run_lenguaje.sh" "$2" "$TMP/pz";;
        jit)      "$TESTS/jit/run_diff.sh" "$2" "$TMP/pz";;
    esac > "$TMP/out" 2>&1
}
for script in examples language jit; do
    run $script "$TMP/good" || { echo "MAL: $script rechaza un programa bueno"; cat "$TMP/out"; fails=1; }
    for bad in killed asan tsan ubsan; do
        if run $script "$TMP/$bad"; then echo "MAL: $script no ve la caída ($bad)"; fails=1; fi
    done
done
exit $fails
