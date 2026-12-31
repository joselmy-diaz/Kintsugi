#!/bin/sh
# Compila e instala (o actualiza) Kintsugi y lo que haya en la carpeta de al lado,
# ../KintsugiProjects: plugins, Trama, Karakuri, el servidor web y las apps ya instaladas.
#   ./install.sh            ./install.sh --help
#
# Se compila todo y se monta en out/stage, y solo si todo fue bien se toca el sistema:
# se copian los archivos que cambiaron, tras guardar los que había. Los complementos se
# compilan contra el Kintsugi de out/stage, no contra el instalado, así que también vale
# la primera vez y cuando cambia el SDK. Cada proyecto se compila en su out/build/install.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
projects=${KINTSUGI_PROJECTS:-$here/../KintsugiProjects}
stage=$here/out/stage
prefix=/usr/local   # el del preset `system`
backups=${XDG_STATE_HOME:-$HOME/.local/state}/kintsugi/backups
pull=0 dry=0 yes="" apps=changed

usage() {
    cat <<END
Usage: ./install.sh [OPTIONS]
  Build and install Kintsugi, the projects in ../KintsugiProjects (KINTSUGI_PROJECTS:
  another folder) and the installed apps that changed. A project that is not there
  is reported and skipped.

  --pull        first get the new commits of each project that has a remote
  --dry-run     build everything and show what would change, without installing it
  --all-apps    install again every app that came from a folder, changed or not
  --no-apps     leave the installed apps alone
  --yes         do not ask before installing each app
  -h, --help    this help

  The files that are replaced are kept in $backups
END
}
say() { printf '\n\033[1m▸ %s\033[0m\n' "$*"; }
warn() { printf '\033[33m! %s\033[0m\n' "$*" >&2; }
fail() { printf '\033[31m✖ %s\033[0m\n' "$*" >&2; exit 1; }
root() { if [ "$(id -u)" -eq 0 ]; then "$@"; else sudo "$@"; fi; }

while [ $# -gt 0 ]; do
    case $1 in
        --pull) pull=1 ;;
        --dry-run) dry=1 ;;
        --all-apps) apps=all ;;
        --no-apps) apps=none ;;
        --yes) yes=--yes ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; fail "unknown option: $1" ;;
    esac
    shift
done

# Con root se compilaría como root, y las apps se instalarían para root.
[ "$(id -u)" -ne 0 ] || fail "run it as your user: it asks for the password only to install"
for tool in git cmake ninja clang tar cmp; do
    command -v $tool > /dev/null || fail "$tool is needed"
done
# Que falten los complementos, o alguno, no para nada: se avisa aquí y al final.
missing=""
if [ -d "$projects" ]; then
    projects=$(cd "$projects" && pwd)
    for name in KintsugiPlugins Trama Karakuri KintsugiWed KintsugiServer KintsugiGateway KintsugiMcp; do
        [ -f "$projects/$name/CMakeLists.txt" ] || missing="$missing $name"
    done
    [ -z "$missing" ] || missing="not found in $projects, so not installed:$missing"
else
    missing="the projects folder was not found ($projects): only Kintsugi is installed"
    projects=""
fi
[ -z "$missing" ] || warn "$missing"

# ------------------------------------------------------------ actualizar
update() {   # carpeta
    git -C "$1" rev-parse --abbrev-ref '@{u}' > /dev/null 2>&1 || { echo "  $(basename "$1"): no remote"; return 0; }
    [ -z "$(git -C "$1" status --porcelain --untracked-files=no)" ] || fail "$1 has changes without a commit: commit them, or run it without --pull"
    echo "  $(basename "$1")"
    git -C "$1" pull --ff-only || fail "$1 could not be updated"
    git -C "$1" submodule update --init --recursive
}
if [ $pull = 1 ]; then
    say "Getting the new commits"
    update "$here"
    if [ -n "$projects" ]; then
        for dir in "$projects"/*/; do if [ -e "$dir/.git" ]; then update "${dir%/}"; fi; done
    fi
fi
[ -e "$here/kit/DataCore/CMakeLists.txt" ] || git -C "$here" submodule update --init --recursive

# ------------------------------------------------------------ compilar y montar
quiet() {   # lo que dice una orden, solo si falla
    if ! "$@" > "$here/out/install.log" 2>&1; then tail -n 40 "$here/out/install.log" >&2; fail "failed: $* (all of it in $here/out/install.log)"; fi
}
build() {   # carpeta preset [opciones de cmake...]
    source=$1; preset=$2; shift 2
    if grep -qs "\"name\": \"$preset\"" "$source/CMakePresets.json"; then set -- --preset "$preset" "$@"
    else set -- -G Ninja -DCMAKE_BUILD_TYPE=Release "$@"; fi
    (cd "$source" && quiet cmake "$@" -B "$source/out/build/install" -DCMAKE_INSTALL_PREFIX=$prefix)
    quiet cmake --build "$source/out/build/install"
}

mkdir -p "$here/out"
rm -rf "$stage"   # lo monta entero cada vez: así no queda nada de antes
say "Building Kintsugi (the first time takes some minutes)"
# Con llvm-profdata, Kintsugi se compila con un perfil de cómo se ejecuta (tests/rendimiento/pgo.sh).
# El perfil se repite solo si cambió algo del código: así, sin cambios, sale lo mismo y no hay nada que instalar.
profile=$here/out/pgo/kintsugi.profdata
if command -v llvm-profdata > /dev/null; then
    if [ ! -f "$profile" ] || [ -n "$(find "$here/kit" "$here/Interpreter" "$here/ctl" "$here/lib" "$here/cmake" "$here/tests/rendimiento" \
            "$here/CMakeLists.txt" "$here/CMakePresets.json" -type f -newer "$profile" -print | head -n 1)" ]; then
        rm -f "$profile"
        # Los objetos ya compilados no saben que el perfil cambió. Con ninja y no con `cmake --build`, que
        # si cambió un CMakeLists.txt configura otra vez y no encuentra el perfil.
        if [ -f "$here/out/build/install/build.ninja" ]; then quiet ninja -C "$here/out/build/install" -t clean; fi
        "$here/tests/rendimiento/pgo.sh" --profile > "$here/out/install.log" 2>&1 || rm -f "$profile"
    fi
    [ -f "$profile" ] || warn "the profile could not be made (see $here/out/install.log): Kintsugi is built without it, a bit slower"
fi
if [ -f "$profile" ] && command -v llvm-profdata > /dev/null; then
    build "$here" system -DKINTSUGI_LTO=ON -DKINTSUGI_PGO_PROFILE="$profile"
else
    build "$here" system -DKINTSUGI_LTO=OFF -DKINTSUGI_PGO_PROFILE=
fi
quiet env DESTDIR="$stage" cmake --install "$here/out/build/install"
ctl=$stage$prefix/bin/kintsugictl

# Los que dan un plugin: buscan Kintsugi. Primero los conocidos, por orden, y luego los demás.
if [ -n "$projects" ]; then
    done_=" "
    for dir in "$projects/KintsugiPlugins" "$projects/Trama" "$projects/Karakuri" "$projects"/*; do
        name=$(basename "$dir")
        case $done_ in *" $name "*) continue ;; esac
        grep -qs 'find_package(Kintsugi ' "$dir/CMakeLists.txt" || continue
        done_="$done_$name "
        # Karakuri incluye las cabeceras de Trama desde su carpeta.
        if [ "$name" = Karakuri ] && [ ! -f "$projects/Trama/include/trama_window.h" ]; then
            warn "Karakuri needs Trama, which was not found: skipped"
            missing="$missing (and Karakuri, which needs Trama)"
            continue
        fi
        say "Building $name"
        build "$dir" system -DKintsugi_DIR="$stage$prefix/lib/cmake/Kintsugi"
        quiet cmake --install "$dir/out/build/install" --prefix "$stage$prefix"
    done
    # La pasarela no usa el SDK: solo kintsugictl, en sus pruebas.
    if [ -f "$projects/KintsugiGateway/CMakeLists.txt" ]; then
        say "Building KintsugiGateway"
        build "$projects/KintsugiGateway" release -DKINTSUGICTL="$ctl"
        quiet cmake --install "$projects/KintsugiGateway/out/build/install" --prefix "$stage$prefix"
    fi
    if [ -f "$projects/KintsugiMcp/CMakeLists.txt" ]; then   # solo .pz: no se compila nada
        say "Building KintsugiMcp"
        build "$projects/KintsugiMcp" release -DKINTSUGICTL="$ctl"
        quiet cmake --install "$projects/KintsugiMcp/out/build/install" --prefix "$stage$prefix"
    fi
    web=$projects/KintsugiWed
    if [ -f "$web/CMakeLists.txt" ]; then
        say "Building KintsugiWed"
        build "$web" release -DKINTSUGICTL="$ctl"
        quiet cmake --install "$web/out/build/install" --prefix "$stage$prefix"
    fi
    # Da el código de las páginas de KintsugiWed.
    server=$projects/KintsugiServer
    if [ -f "$server/CMakeLists.txt" ] && [ ! -f "$web/CMakeLists.txt" ]; then
        warn "KintsugiServer needs KintsugiWed, which was not found: skipped"
        missing="$missing (and KintsugiServer, which needs KintsugiWed)"
    elif [ -f "$server/CMakeLists.txt" ]; then
        say "Building KintsugiServer"
        plugins=$stage$prefix/lib/kintsugi/plugins
        build "$server" release -DKINTSUGICTL="$ctl" -DKINTSUGI_WED="$web" -DSERVE_PLUGIN_PATH="$plugins"
        quiet cmake --install "$server/out/build/install" --prefix "$stage$prefix"
        # El servidor en .pz necesita los plugins http, process y watch.
        if [ -f "$plugins/libhttp.so" ] && [ -f "$plugins/libprocess.so" ] && [ -f "$plugins/libwatch.so" ]; then
            quiet cmake --build "$server/out/build/install" --target kintsugi-server-next
            quiet cmake --install "$server/out/build/install" --prefix "$stage$prefix" --component kintsugi-server-next
        fi
    fi
fi

# ------------------------------------------------------------ lo que cambia
list=$here/out/install.changed   # rutas sin la primera /
(cd "$stage" && find . \( -type f -o -type l \) -print) | sed 's|^\./||' | sort | while IFS= read -r file; do
    if [ -L "$stage/$file" ]; then
        [ -L "/$file" ] && [ "$(readlink "$stage/$file")" = "$(readlink "/$file")" ] && continue
    elif [ ! -L "/$file" ] && cmp -s "$stage/$file" "/$file"; then continue
    fi
    printf '%s\n' "$file"
done > "$list"

say "Changes in the system"
if [ -s "$list" ]; then sed 's|^|  /|' "$list"; else echo "  none: it is up to date"; fi

# ------------------------------------------------------------ instalar
daemon() {   # start | stop | running
    if command -v dinitctl > /dev/null && [ -e /run/dinitctl ]; then
        case $1 in running) pgrep -x kintsugid > /dev/null ;; *) root dinitctl "$1" kintsugi ;; esac
    elif [ -d /run/systemd/system ]; then
        case $1 in running) systemctl is-active --quiet kintsugi ;; start) root systemctl daemon-reload; root systemctl start kintsugi ;; *) root systemctl "$1" kintsugi ;; esac
    else return 1; fi
}
gateway() {   # start | stop | running: el servicio kintsugi-gateway, no una pasarela arrancada a mano
    if command -v dinitctl > /dev/null && [ -e /run/dinitctl ]; then
        case $1 in
            running) root dinitctl --quiet is-started kintsugi-gateway > /dev/null 2>&1 ;;
            # dinit guarda la descripción que leyó: sin `reload` seguiría con la de antes.
            start) root dinitctl reload kintsugi-gateway || true; root dinitctl start kintsugi-gateway ;;
            *) root dinitctl "$1" kintsugi-gateway ;;
        esac
    elif [ -d /run/systemd/system ]; then
        case $1 in running) systemctl is-active --quiet kintsugi-gateway ;; start) root systemctl daemon-reload; root systemctl start kintsugi-gateway ;; *) root systemctl "$1" kintsugi-gateway ;; esac
    else return 1; fi
}
start_again() {   # lo que se paró, el demonio primero; falla si algo no arranca
    bad=0
    if [ $stopped = 1 ]; then stopped=0; daemon start || bad=1; fi
    if [ $gateway_stopped = 1 ]; then gateway_stopped=0; gateway start || bad=1; fi
    return $bad
}
if [ -s "$list" ] && [ $dry = 0 ]; then
    say "Installing"
    root true   # la contraseña, antes de parar nada
    mkdir -p "$backups"
    saved=$backups/$(date +%Y-%m-%d-%H%M%S).tgz
    old=$here/out/install.old
    while IFS= read -r file; do if [ -e "/$file" ] || [ -L "/$file" ]; then printf '%s\n' "$file"; fi; done < "$list" > "$old"
    if [ -s "$old" ]; then
        tar czf "$saved" -C / -T "$old" || fail "the current files could not be saved"
        echo "  Saved the files in use. To go back: sudo tar xzf $saved -C /   (with the daemon stopped)"
    fi
    if ! id -u kintsugi > /dev/null 2>&1; then root useradd -r -s /usr/bin/nologin -d /var/lib/kintsugi kintsugi; fi
    # El demonio solo se para si cambia algo suyo, y la pasarela, si cambia ella o se para él: con
    # el servicio de antes (`depends-on`), dinit no deja parar el demonio con la pasarela en marcha.
    stopped=0 gateway_stopped=0 restart_daemon=0
    if grep -qE 'bin/kintsugid$|lib/libkintsugi_vm|lib/kintsugi/(kintsugi-installer|plugins/[^/]*\.so)$|dinit\.d/kintsugi$|system/kintsugi\.service$|polkit' "$list" && daemon running; then restart_daemon=1; fi
    trap start_again EXIT   # vuelven a arrancar también si algo falla
    if { [ $restart_daemon = 1 ] || grep -qE 'plugins/kintsugi-gateway/kintsugi-gateway$|dinit\.d/kintsugi-gateway$|system/kintsugi-gateway\.service$' "$list"; } && gateway running; then
        gateway_stopped=1
        gateway stop
    fi
    if [ $restart_daemon = 1 ]; then
        stopped=1
        daemon stop
    fi
    # Borrar antes de copiar: un programa abierto sigue con el archivo que tenía.
    root sh -c 'set -e; umask 022; while IFS= read -r file; do
        mkdir -p "/$(dirname "$file")"
        cp -P --preserve=mode,timestamps --remove-destination "$1/$file" "/$file"
    done < "$2"; if command -v ldconfig > /dev/null; then ldconfig; fi' sh "$stage" "$list" || fail "it could not be installed; the old files are in $saved"
    trap - EXIT
    start_again || fail "the files were installed, but a service could not be started again"
    echo "  Installed $(wc -l < "$list") files"
fi

# ------------------------------------------------------------ apps
if [ $apps != none ]; then
    # En el ensayo, los .pz se leen con el Kintsugi recién compilado.
    [ $dry = 1 ] || ctl=$prefix/bin/kintsugictl
    export KINTSUGI_PLUGIN_PATH="${ctl%/bin/kintsugictl}/lib/kintsugi/plugins"
    quiet "$ctl" -i -o "$here/out/reference.kbc" "$here/tools/changed_apps.pz"
    all=""; if [ $apps = all ]; then all=--all; fi
    "$ctl" "$here/tools/changed_apps.pz" -- $all "$here/out/reference.kbc" > "$here/out/install.apps" || fail "the installed apps could not be read"
    unset KINTSUGI_PLUGIN_PATH
    say "Apps to install again"
    [ -s "$here/out/install.apps" ] || echo "  none"
    tab=$(printf '\t')
    failed=""
    # Por el descriptor 3: `install` pregunta por la entrada de siempre.
    while IFS=$tab read -r name file why <&3; do
        echo "  $name ($why): $file"
        [ $dry = 1 ] || (cd "$(dirname "$file")" && "$ctl" install "$file" --name "$name" $yes) || failed="$failed $name"
    done 3< "$here/out/install.apps"
    [ -z "$failed" ] || fail "not installed:$failed"
fi

say "Done"
[ -z "$missing" ] || warn "$missing"
if [ $dry = 1 ]; then echo "  Nothing was installed (--dry-run)"
elif daemon running; then "$prefix/bin/kintsugictl" status
elif [ -e /run/dinitctl ]; then echo "  The daemon is stopped. To start it: sudo dinitctl enable kintsugi"
else echo "  The daemon is stopped. To start it: sudo systemctl enable --now kintsugi"; fi
if [ -x "$prefix/lib/kintsugi/plugins/kintsugi-gateway/kintsugi-gateway" ] && [ ! -e /etc/kintsugi/gateway.conf ]; then
    echo "  To use this daemon from other computers: kintsugictl gateway setup"
fi
