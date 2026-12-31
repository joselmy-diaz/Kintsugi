# Versión mínima de CMake
cmake_minimum_required(VERSION 3.20)
project(kintsugiVm LANGUAGES C)

# Habilitar optimización en modo Release
set(CMAKE_C_FLAGS_RELEASE "-O2")

# DataCore lo construye el CMakeLists.txt principal

# --- Forzar Clang como compilador ---
set(CMAKE_C_COMPILER clang)
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Archivos fuente de la biblioteca VM (sin main.c). Del demonio solo va lo
# que usan también el cliente, el instalador y el plugin `daemon`: rutas,
# tokens, el cliente del socket y el puente (src/demonio/puente.c).
set(VM_LIB_SOURCE 
    src/bytecode.c
    src/bytecode_debug.c
    src/verify.c
    src/directives.c
    src/vm_output.c
    src/demonio/rutas.c
    src/demonio/token.c
    src/demonio/acceso.c
    src/demonio/cuentas.c
    src/demonio/archivos.c
    src/demonio/cliente.c
    src/demonio/ejecucion.c
    src/demonio/puente.c
    src/engine/math.c
    src/engine/root.c
    src/engine/values.c
    src/engine/vm_log.c
    src/engine/core.c
    src/engine/executor.c
    src/engine/slow_paths.c
    src/engine/profile.c
    src/engine/methods.c
    src/engine/errors.c
    src/jit/jit.c
    src/jit/runtime.c
    src/waiter.c
    src/scheduler.c
    src/utils/string_utils.c
    src/vm_api.c
    src/utils/json.c
    src/kintsugi_plugin_api.c
    src/plugin_autoload.c
    src/plugin_info.c
    src/plugin_symbols.c
)

# --- Crear biblioteca compartida de la VM ---
add_library(kintsugi_vm SHARED ${VM_LIB_SOURCE})
# Perfil por opcode (preset profile; docs/implementation/jit.md, fase 0).
option(KINTSUGI_PROFILE "Contar opcodes y ciclos en el executor (solo para medir)" OFF)
if(KINTSUGI_PROFILE)
    target_compile_definitions(kintsugi_vm PRIVATE KINTSUGI_PROFILE=1)
endif()
# JIT de base con sljit (docs/implementation/jit.md, fase 2): solo x86-64 y
# aarch64; sin él (o con KINTSUGI_JIT=off al ejecutar) todo va por el intérprete.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|aarch64|arm64)$")
    set(KINTSUGI_JIT_DEFAULT ON)
else()
    set(KINTSUGI_JIT_DEFAULT OFF)
endif()
option(KINTSUGI_JIT "Compilar los bucles calientes a código máquina (sljit)" ${KINTSUGI_JIT_DEFAULT})
if(KINTSUGI_JIT)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Sljit.cmake)
    target_link_libraries(kintsugi_vm PRIVATE kintsugi_sljit)
    target_compile_definitions(kintsugi_vm PRIVATE KINTSUGI_JIT=1)
endif()
target_include_directories(kintsugi_vm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_include_directories(kintsugi_vm PUBLIC 
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
    ${CMAKE_BINARY_DIR}
)
target_link_libraries(kintsugi_vm PUBLIC DataCore dl pthread m)

# Firmar y verificar tokens (Ed25519 de OpenSSL) no va en la biblioteca: lo
# enlazan solo kintsugid y kintsugi-installer (src/demonio/firma.c). Así
# kintsugictl y kintsugiVm no cargan libcrypto (~0,8 ms en cada arranque).
find_package(OpenSSL REQUIRED COMPONENTS Crypto)

# Cliente del demonio de otra máquina a través de una pasarela WebSocket
# (src/remoto/): lo usan el plugin daemon (daemon.connect, KINTSUGI_REMOTE)
# y kintsugictl remote check y connect (emparejar.c). La pasarela (kintsugi-gateway) es otro proyecto.
find_package(OpenSSL 3.5 REQUIRED COMPONENTS SSL Crypto)   # 3.5: ML-KEM
find_package(Threads REQUIRED)
add_library(kintsugi_remoto STATIC src/remoto/remoto.c src/remoto/websocket.c src/remoto/emparejar.c
    src/remoto/terminal.c src/remoto/buscar.c)
target_include_directories(kintsugi_remoto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/remoto ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(kintsugi_remoto PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
# Va también dentro del plugin daemon (un .so).
set_target_properties(kintsugi_remoto PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(kintsugi_remoto PRIVATE -Wall -Wextra)

# Las llamadas internas (VM -> DataCore, vm_run -> executor) van directas y no
# por la PLT: un 16 % más rápido (tests/rendimiento). Solo funciones: las
# variables (root, dc_pools) siguen siendo una sola copia en el proceso.
# DataCore está solo dentro de esta biblioteca (el cliente y los plugins la usan).
target_link_options(kintsugi_vm PRIVATE -Wl,-Bsymbolic-functions)

# Exportar símbolos para plugins
set_target_properties(kintsugi_vm PROPERTIES 
    ENABLE_EXPORTS ON
    VERSION 1.0.0
    SOVERSION 2
)

# --- Crear ejecutable de la VM (usa la biblioteca) ---
add_executable(${PROJECT_NAME} src/main.c)
target_link_libraries(${PROJECT_NAME} PRIVATE kintsugi_vm)
install(TARGETS ${PROJECT_NAME} kintsugi_vm RUNTIME DESTINATION bin LIBRARY DESTINATION lib)

# --- El demonio: otro ejecutable (docs/implementation/vm-demonio.md) ---
# Scripts instalados, socket, polkit, estado global y módulos. Usa la VM de
# la biblioteca; el plugin `daemon` le llega por el puente (kdemonio_registrar).
add_executable(kintsugid
    src/demonio/main.c
    src/demonio/demonio.c
    src/demonio/confinar.c
    src/demonio/pantalla.c
    src/demonio/terminales.c
    src/demonio/estado.c
    src/demonio/registro.c
    src/demonio/series.c
    src/demonio/scripts.c
    src/demonio/puente_scripts.c
    src/demonio/puente_archivos.c
    src/demonio/sistema.c
    src/demonio/sistema_systemd.c
    src/demonio/encargos.c
    src/demonio/modulos.c
    src/demonio/memoria.c
    src/demonio/conexiones.c
    src/demonio/protocolo.c
    src/demonio/ordenes.c
    src/demonio/procesos.c
    src/demonio/remotas.c
    src/demonio/accesos.c
    src/demonio/ayudante.c
    src/demonio/quien.c
    src/demonio/auditoria.c
    src/demonio/emparejar.c
    src/demonio/peticiones.c
    src/demonio/nombres.c
    src/demonio/pasarela.c
    src/demonio/respuestas.c
    src/demonio/estado_global.c
    src/demonio/polkit.c
    src/demonio/firma.c
)
target_include_directories(kintsugid PRIVATE src)
target_compile_definitions(kintsugid PRIVATE KINTSUGI_PREFIJO="${CMAKE_INSTALL_PREFIX}")
target_link_libraries(kintsugid PRIVATE kintsugi_vm OpenSSL::Crypto)
# D-Bus para preguntar a polkit.
find_package(PkgConfig)
if(PkgConfig_FOUND)
    pkg_check_modules(DBUS IMPORTED_TARGET dbus-1)
endif()
if(DBUS_FOUND)
    target_link_libraries(kintsugid PRIVATE PkgConfig::DBUS)
    target_compile_definitions(kintsugid PRIVATE KINTSUGI_CON_DBUS=1)
    message(STATUS "Demonio: polkit por D-Bus ${DBUS_VERSION}")
else()
    message(WARNING "Without dbus-1 the daemon cannot ask polkit (only root and --test-permissions)")
endif()
install(TARGETS kintsugid RUNTIME DESTINATION bin)

# Ayudante con root para instalar scripts del demonio (lo lanza pkexec). No usa
# la biblioteca de la VM: lleva dentro solo lo que necesita (rutas, tokens,
# firma y JSON) y lo que no usa de esos archivos se quita al enlazar. Lo que
# corre como root no carga un ejecutor de bytecode ni plugins (prueba InstallerLinks).
add_executable(kintsugi-installer src/instalador.c src/instalador_pasarela.c src/demonio/firma.c src/demonio/token.c
    src/demonio/acceso.c src/demonio/cuentas.c src/instalador_acceso.c src/instalador_cuentas.c src/instalador_complementos.c src/instalador_carpetas.c src/instalador_remoto.c
    src/instalador_pantalla.c src/instalador_terminales.c src/demonio/confinar.c
    src/demonio/rutas.c src/demonio/pasarela.c src/utils/json.c src/utils/string_utils.c)
target_include_directories(kintsugi-installer PRIVATE src include)
target_compile_definitions(kintsugi-installer PRIVATE KINTSUGI_WITHOUT_VM=1 KINTSUGI_PREFIJO="${CMAKE_INSTALL_PREFIX}")
target_compile_options(kintsugi-installer PRIVATE -ffunction-sections -fdata-sections)
target_link_options(kintsugi-installer PRIVATE -Wl,--gc-sections -Wl,--as-needed)
target_link_libraries(kintsugi-installer PRIVATE DataCore OpenSSL::Crypto m)
install(TARGETS kintsugi-installer RUNTIME DESTINATION lib/kintsugi)

add_subdirectory(plugins)



# --- Servicio del demonio, polkit y usuario (Linux) ---
# KINTSUGI_INIT: dinit, systemd o none (por defecto, el sistema de inicio en marcha). Diseño: docs/implementation/vm-demonio.md
if (UNIX AND NOT APPLE)
    if(EXISTS "/run/dinitctl" OR EXISTS "/etc/dinit.d")
        set(_kintsugi_init_auto dinit)
    elseif(EXISTS "/run/systemd/system")
        set(_kintsugi_init_auto systemd)
    else()
        set(_kintsugi_init_auto none)
    endif()
    set(KINTSUGI_INIT "${_kintsugi_init_auto}" CACHE STRING "Service to install: dinit, systemd or none")
    set_property(CACHE KINTSUGI_INIT PROPERTY STRINGS dinit systemd none)
    if(NOT KINTSUGI_INIT MATCHES "^(dinit|systemd|none)$")
        message(FATAL_ERROR "KINTSUGI_INIT: dinit, systemd or none, not \"${KINTSUGI_INIT}\"")
    endif()
    set(KINTSUGI_USER "kintsugi" CACHE STRING "User the daemon runs as")
    # polkit solo lee sus acciones de /usr/share/polkit-1/actions.
    set(KINTSUGI_POLKIT_DIR "/usr/share/polkit-1/actions" CACHE PATH "polkit actions directory")

    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/kintsugi.dinit.in ${CMAKE_CURRENT_BINARY_DIR}/kintsugi @ONLY)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/kintsugi.service.in ${CMAKE_CURRENT_BINARY_DIR}/kintsugi.service @ONLY)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/org.kintsugi.daemon.policy.in
                   ${CMAKE_CURRENT_BINARY_DIR}/org.kintsugi.daemon.policy @ONLY)
    if(KINTSUGI_INIT STREQUAL "dinit")
        # Servicio del sistema: dinit busca en <prefijo>/lib/dinit.d
        # (/usr/local/lib/dinit.d). Se activa con `sudo dinitctl enable kintsugi`.
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/kintsugi DESTINATION lib/dinit.d)
    elseif(KINTSUGI_INIT STREQUAL "systemd")
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/kintsugi.service DESTINATION lib/systemd/system)
    endif()
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/org.kintsugi.daemon.policy DESTINATION ${KINTSUGI_POLKIT_DIR})
    # El usuario del demonio (sin shell ni contraseña), si se instala de verdad.
    install(CODE "
        if(\"\$ENV{DESTDIR}\" STREQUAL \"\")
            execute_process(COMMAND id -u ${KINTSUGI_USER} RESULT_VARIABLE _sin_usuario OUTPUT_QUIET ERROR_QUIET)
            if(_sin_usuario)
                message(STATUS \"Creating the user ${KINTSUGI_USER}\")
                execute_process(COMMAND useradd -r -s /usr/bin/nologin -d /var/lib/kintsugi ${KINTSUGI_USER})
            endif()
        endif()")
    message(STATUS "Daemon service: ${KINTSUGI_INIT} (user ${KINTSUGI_USER})")
endif()


# --- Cabeceras públicas y find_package(Kintsugi) para plugins de otros proyectos ---
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Sdk.cmake)

# --- Pruebas de la VM (solo la biblioteca; las de integración están en tests/) ---
add_subdirectory(tests)
