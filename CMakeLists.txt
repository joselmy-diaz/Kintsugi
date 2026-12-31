cmake_minimum_required(VERSION 3.10)

project(Kintsugi)
enable_testing()

# Sanitizers (los presets debug-asan y debug-tsan lo fijan). ASan y TSan no se
# pueden combinar en el mismo build.
set(KINTSUGI_SANITIZER "" CACHE STRING "Sanitizer: vacío, address o thread")
set_property(CACHE KINTSUGI_SANITIZER PROPERTY STRINGS "" address thread)
if(KINTSUGI_SANITIZER STREQUAL "address")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=address,undefined)
elseif(KINTSUGI_SANITIZER STREQUAL "thread")
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
elseif(KINTSUGI_SANITIZER)
    message(FATAL_ERROR "KINTSUGI_SANITIZER debe ser vacío, address o thread")
endif()
# Fuzzing (preset fuzz; tests/fuzz, docs/implementation/seguridad-memoria.md):
# todo el código con la cobertura de libFuzzer, ASan y UBSan; solo los harness
# enlazan el main de libFuzzer (-fsanitize=fuzzer). No se mezcla con
# KINTSUGI_SANITIZER, que añadiría sus banderas detrás de estas.
option(KINTSUGI_FUZZ "Compilar los fuzzers de tests/fuzz (clang)" OFF)
if(KINTSUGI_FUZZ)
    if(KINTSUGI_SANITIZER)
        message(FATAL_ERROR "KINTSUGI_FUZZ ya pone ASan y UBSan: deja KINTSUGI_SANITIZER vacío")
    endif()
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "KINTSUGI_FUZZ necesita clang (libFuzzer)")
    endif()
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined
                        -fno-omit-frame-pointer -O1)
    add_link_options(-fsanitize=address,undefined)
endif()
# Compilación endurecida (docs/implementation/seguridad-memoria.md, fase 3):
# si queda un desbordamiento sin descubrir, que el programa se pare en vez de
# dejar que alguien tome el control. Por defecto en Release (preset system, lo
# que se instala); el preset release lo apaga porque sirve para medir y cuesta
# ~17 % en medir.sh. No con sanitizers, que ya comprueban más y chocan con FORTIFY.
if(CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$" AND NOT KINTSUGI_SANITIZER AND NOT KINTSUGI_FUZZ)
    set(kintsugi_harden_default ON)
else()
    set(kintsugi_harden_default OFF)
endif()
option(KINTSUGI_HARDEN "FORTIFY, protector de pila, CET, PIE y RELRO completo" ${kintsugi_harden_default})
if(KINTSUGI_HARDEN AND (KINTSUGI_SANITIZER OR KINTSUGI_FUZZ))
    message(FATAL_ERROR "KINTSUGI_HARDEN no se combina con sanitizers ni con KINTSUGI_FUZZ")
endif()
if(KINTSUGI_HARDEN)
    # FORTIFY: memcpy, strcpy, snprintf... comprueban el tamaño del destino
    # cuando el compilador lo conoce (necesita -O1 o más; lo da Release).
    add_compile_options(-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3
                        -fstack-protector-strong -fstack-clash-protection
                        $<$<COMPILE_LANGUAGE:C>:-Wformat=2> -Werror=format-security)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i.86")
        add_compile_options(-fcf-protection=full)   # CET: IBT y pila sombra
    endif()
    # PIE en los ejecutables (las direcciones cambian en cada arranque); las
    # bibliotecas estáticas que enlazan, con -fPIC.
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    string(APPEND CMAKE_EXE_LINKER_FLAGS " -pie")
    # RELRO completo: la GOT queda de solo lectura tras cargar (los plugins ya
    # se abren con RTLD_NOW, así que resolver todo al cargar no cambia nada).
    add_link_options(-Wl,-z,relro,-z,now -Wl,-z,noexecstack)
    message(STATUS "Compilación endurecida (KINTSUGI_HARDEN)")
endif()
# Fase 13: avisos en todo el proyecto; llamar a una función sin declarar es error.
add_compile_options($<$<COMPILE_LANGUAGE:C>:-Wall> $<$<COMPILE_LANGUAGE:C>:-Wextra>
                    $<$<COMPILE_LANGUAGE:C>:-Werror=implicit-function-declaration>)
set(CMAKE_C_FLAGS_RELEASE "-O2")
set(CMAKE_CXX_FLAGS_RELEASE "-O2")
# Binarios más pequeños (docs/implementation/menos-codigo.md): cada función y
# cada dato en su sección, y el enlazador quita las que nadie usa. Lo que un
# plugin exporta (kfn_*, version-script) se queda. Medir: tests/rendimiento/tamano.sh.
if(CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$" AND NOT KINTSUGI_SANITIZER AND NOT KINTSUGI_FUZZ)
    set(kintsugi_small_default ON)
else()
    set(kintsugi_small_default OFF)
endif()
option(KINTSUGI_SMALL "Quitar al enlazar las funciones y datos que nadie usa" ${kintsugi_small_default})
if(KINTSUGI_SMALL)
    add_compile_options(-ffunction-sections -fdata-sections)
    add_link_options(-Wl,--gc-sections)
endif()
# LTO (docs/implementation/datacore-rapido.md, fase 0): el compilador ve a la
# vez DataCore y la VM y puede meter dc_array_get y compañía dentro del
# executor. Solo en esas dos (van juntas en libkintsugi_vm): en todo el
# proyecto sumaba ~100 KB (+36 un plugin y otros) sin hacer nada más
# rápido. Se aplica más abajo, tras crear los objetivos. Medir:
# tests/rendimiento/instrucciones.sh (o contar.sh sin valgrind) y tamano.sh.
option(KINTSUGI_LTO "Optimizar al enlazar (LTO) la VM y DataCore" OFF)
if(KINTSUGI_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT kintsugi_ipo_ok OUTPUT kintsugi_ipo_error LANGUAGES C)
    if(NOT kintsugi_ipo_ok)
        message(WARNING "KINTSUGI_LTO: el compilador no admite LTO (${kintsugi_ipo_error})")
    endif()
endif()
# PGO (optimizar con un perfil de ejecución): tests/rendimiento/pgo.sh compila
# con KINTSUGI_PGO_GENERATE (preset pgo-generate), ejecuta programas de
# prueba, junta el perfil con llvm-profdata y compila con KINTSUGI_PGO_PROFILE
# (preset release-pgo). Solo con clang: el perfil es el de LLVM.
option(KINTSUGI_PGO_GENERATE "Compilar instrumentado para sacar un perfil (PGO)" OFF)
set(KINTSUGI_PGO_PROFILE "" CACHE FILEPATH "Perfil .profdata con el que optimizar (PGO)")
if(KINTSUGI_PGO_GENERATE OR KINTSUGI_PGO_PROFILE)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "PGO: hace falta clang (el perfil es de LLVM)")
    endif()
    if(KINTSUGI_PGO_GENERATE)
        add_compile_options(-fprofile-instr-generate)
        add_link_options(-fprofile-instr-generate)
    else()
        if(NOT EXISTS "${KINTSUGI_PGO_PROFILE}")
            message(FATAL_ERROR "PGO: no existe ${KINTSUGI_PGO_PROFILE} (genéralo con tests/rendimiento/pgo.sh)")
        endif()
        # Código que el perfil no vio o que cambió desde entonces: se compila
        # como siempre, sin avisos (el perfil se regenera con pgo.sh).
        add_compile_options(-fprofile-instr-use=${KINTSUGI_PGO_PROFILE}
                            -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date
                            -Wno-profile-instr-missing)
        add_link_options(-fprofile-instr-use=${KINTSUGI_PGO_PROFILE})
        message(STATUS "PGO con ${KINTSUGI_PGO_PROFILE}")
    endif()
endif()
set(CMAKE_SKIP_BUILD_RPATH FALSE)
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)

# Instalado: bin/ -> ../lib, lib/kintsugi/ (ayudante) -> .., plugins -> ../..
set(CMAKE_INSTALL_RPATH "$ORIGIN/lib;$ORIGIN/../lib;$ORIGIN/..;$ORIGIN/../..")
set(CMAKE_BUILD_RPATH "$ORIGIN/lib")


set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)


message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
# ON: plugins y datos desde la carpeta de compilación aunque no sea Debug
# (preset release: binarios optimizados que se ejecutan sin instalar).
option(KINTSUGI_EN_BUILD "Usar plugins y datos de la carpeta de compilación" OFF)
if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR KINTSUGI_EN_BUILD)
    set(KINTSUGI_DATA_DIR  "${CMAKE_SOURCE_DIR}/bytecode")
    set(PLUGIN_OUTPUT_DIR "${CMAKE_BINARY_DIR}/plugins")
elseif(CMAKE_BUILD_TYPE STREQUAL "Beta")
    set(KINTSUGI_DATA_DIR  "./bytecode")
    set(PLUGIN_OUTPUT_DIR "./plugins")
else()
    set(KINTSUGI_DATA_DIR  "${CMAKE_INSTALL_PREFIX}/etc/kintsugi")
    # Donde los deja `cmake --install` (kit/vm/plugins).
    set(PLUGIN_OUTPUT_DIR "${CMAKE_INSTALL_PREFIX}/lib/kintsugi/plugins")
endif()

# La versión de Kintsugi: la muestran el logo (--help, la shell) y -v.
set(KINTSUGI_VERSION "0.001")

configure_file(
    ${CMAKE_SOURCE_DIR}/config.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/config.h
)
include_directories(${CMAKE_CURRENT_BINARY_DIR})


# DataCore: el núcleo de valores (KValue) que usa todo el proyecto.
# Otra copia de DataCore (p. ej. para probar un cambio antes de subirlo al submódulo).
set(KINTSUGI_DATACORE_DIR "${CMAKE_SOURCE_DIR}/kit/DataCore" CACHE PATH "Carpeta de DataCore")
add_subdirectory(${KINTSUGI_DATACORE_DIR} DataCore)
# Clang 16+ y GCC 14+ tratan los punteros incompatibles como error, y DataCore
# (submódulo: no se modifica desde aquí) tiene alguno. Solo se rebaja a aviso.
if(TARGET DataCore AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(DataCore PRIVATE -Wno-error=incompatible-pointer-types)
endif()
add_subdirectory(${CMAKE_SOURCE_DIR}/kit/vm/)
# Release: sin las comprobaciones de depuración de DataCore (dueño de cada
# valor en cada retain/release y acceso) ni las de la VM. CMAKE_C_FLAGS_RELEASE
# es "-O2" sin -DNDEBUG para que las pruebas con assert() sigan funcionando, así
# que se pone solo en estas dos bibliotecas (sus assert no tienen efectos) y en el
# instalador, que lleva dentro archivos de las dos.
foreach(objetivo DataCore kintsugi_vm kintsugi-installer)
    target_compile_definitions(${objetivo} PRIVATE $<$<CONFIG:Release>:NDEBUG>)
    if(KINTSUGI_LTO AND kintsugi_ipo_ok)
        set_property(TARGET ${objetivo} PROPERTY INTERPROCEDURAL_OPTIMIZATION ON)
    endif()
endforeach()
# Cada función en su propia línea de caché: los bucles del JIT tardan hasta un 11 %
# menos (+2,8 % de tamaño), y añadir código en un sitio no cambia la velocidad de otro.
foreach(objetivo DataCore kintsugi_vm)
    target_compile_options(${objetivo} PRIVATE $<$<CONFIG:Release>:-falign-functions=64>)
endforeach()
# DataCore también la enlazan sin LTO kintsugictl y sus pruebas:
# con objetos "gordos" llevan el código máquina además del bitcode.
if(KINTSUGI_LTO AND kintsugi_ipo_ok AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(DataCore PRIVATE -ffat-lto-objects)
endif()
add_subdirectory(Interpreter)
include(ctl/kintsugictl.cmake)   # el cliente: ctl/

# Todas las pruebas (menos las de DataCore, en su submódulo).
add_subdirectory(tests)
if(KINTSUGI_FUZZ)
    add_subdirectory(tests/fuzz)
endif()
