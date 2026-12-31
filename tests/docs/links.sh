#!/bin/sh
# Rutas citadas en la documentación que no existen: `docs/x.md`, `kit/...`,
# enlaces [texto](ruta) de Markdown. Uso: links.sh [raíz del repositorio]
# Sale con el número de rutas rotas (0 = todo bien).
ROOT=${1:-$(cd "$(dirname "$0")/../.." && pwd)}
cd "$ROOT" || exit 1
broken=0
for doc in CLAUDE.md README.md CONTRIBUTING.md docs/*.md docs/vm/*.md lib/README.md examples/README.md Interpreter/README.md; do
    [ -f "$doc" ] || continue
    dir=$(dirname "$doc")
    # Rutas entre comillas invertidas que empiezan por una carpeta del repositorio
    # y enlaces de Markdown relativos.
    { grep -oE '`(docs|kit|src|ctl|lib|tests|examples|Interpreter|cmake)/[^` ]+`' "$doc" | tr -d '`' | sed 's/^/R /'
      grep -oE '\]\([^)#: ]+(#[^)]*)?\)' "$doc" | sed -E 's/^\]\(([^)#]*).*/\1/' | grep -v '^$' | sed 's/^/L /'; } |
    sort -u | while read kind path; do
        path=${path%%:*}                         # archivo.c:123
        case $path in *'*'*|*'<'*|*NOMBRE*|*'['*|*X*|*/x/*|*/vN/*|lib/fs.pz) continue ;; esac   # patrones, no rutas
        # Binarios: solo están si se ha compilado (en la integración continua, no).
        case $path in kit/vm/kintsugiVm|kit/vm/kintsugid) continue ;; esac
        # Desde la raíz o desde la carpeta del documento (kit/vm/README.md
        # cita src/verify.c); los binarios están en out/build/<preset>/.
        [ -e "$path" ] || [ -e "$dir/$path" ] || [ -e "out/build/debug-asan/$path" ] ||
            [ -e "out/build/release/$path" ] || echo "$doc: $path"
    done
done > "${TMPDIR:-/tmp}/kintsugi-links.$$"
broken=$(wc -l < "${TMPDIR:-/tmp}/kintsugi-links.$$")
cat "${TMPDIR:-/tmp}/kintsugi-links.$$"; rm -f "${TMPDIR:-/tmp}/kintsugi-links.$$"
[ "$broken" -eq 0 ] && echo "docs: no broken paths"
exit "$broken"
