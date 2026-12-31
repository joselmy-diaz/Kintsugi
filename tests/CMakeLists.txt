# Pruebas de integración: las que necesitan el cliente, la VM o varios
# módulos a la vez. Las de una sola biblioteca están junto a ella
# (kit/vm/tests y las de DataCore). Las que abren ventanas están en los
# proyectos de esos plugins (tests/scripts), que usan este Kintsugi con su SDK.

# Un descriptor de Trama para las pruebas que solo compilan programas que la
# importan: no hace falta que esté instalada.
set(PLUGINS_DE_PRUEBA "KINTSUGI_PLUGIN_PATH=${CMAKE_CURRENT_SOURCE_DIR}/plugins")

# --- Lenguaje: cada lenguaje/*.pz se compara con su .esperado ---------------
add_test(NAME lenguaje_pz
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/run_lenguaje.sh
            $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje)
set_tests_properties(lenguaje_pz PROPERTIES LABELS "e2e" TIMEOUT 180)

# ffi: solo si se compiló el plugin (necesita libffi). Mismo formato que lenguaje/.
if(TARGET ffi)
    add_test(NAME ffi_pz
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/run_lenguaje.sh
                $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/ffi)
    set_tests_properties(ffi_pz PROPERTIES LABELS "e2e" TIMEOUT 60)
endif()

# En un script, bind solo con llaves: bind="x" es un error al compilar.
add_test(NAME bind_texto
    COMMAND $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/errors/bind_text.pz)
set_tests_properties(bind_texto PROPERTIES LABELS "e2e" TIMEOUT 60
    ENVIRONMENT "SDL_VIDEODRIVER=dummy"
    PASS_REGULAR_EXPRESSION "bind expects a variable or a field: bind=\\{name\\}")

# Y no con una variable local: al dibujar ya no existe.
add_test(NAME bind_local
    COMMAND $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/errors/bind_local.pz)
set_tests_properties(bind_local PROPERTIES LABELS "e2e" TIMEOUT 60
    ENVIRONMENT "KINTSUGI_PLUGIN_PATH=${CMAKE_CURRENT_SOURCE_DIR}/plugins"   # sin Trama: basta su descriptor
    PASS_REGULAR_EXPRESSION "bind_local.pz:4: bind needs a global variable or a field of an object: 'value' is a local variable")

# Lo que captura una función no se puede cambiar desde fuera (leerlo: TramaLanguage, en Trama).
add_test(NAME closure_write
    COMMAND $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/errors/closure_write.pz)
set_tests_properties(closure_write PROPERTIES LABELS "e2e" TIMEOUT 60
    PASS_REGULAR_EXPRESSION "cannot change '__call' of a function.*still: \\[1\\]")

# Llamar a null no se calla por otro error de la misma línea.
add_test(NAME null_call
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/errors/null_call.sh
            $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/errors)
set_tests_properties(null_call PROPERTIES LABELS "e2e" TIMEOUT 60)

# Un import circular se rechaza con un mensaje claro.
add_test(NAME modulos_circular
    COMMAND $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/modulos/ciclo_a.pz)
set_tests_properties(modulos_circular PROPERTIES
    PASS_REGULAR_EXPRESSION "circular import"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

# --- De punta a punta: ctl (.pz) -> bytecode (.kbc) -> VM -------------------
# Errores y avisos de !# import (lib.x actual, !# export, lib.x = v).
add_test(NAME modulos_import
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/import/run_import.sh $<TARGET_FILE:kintsugictl> ${CMAKE_SOURCE_DIR}/lib)
set_tests_properties(modulos_import PROPERTIES LABELS "e2e" TIMEOUT 120)

# Límites del compilador con un error claro (objetos de más de 255 campos).
add_test(NAME compiler_limits
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/limits/run_limits.sh
            $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/limits)
set_tests_properties(compiler_limits PROPERTIES LABELS "e2e" TIMEOUT 60)

add_test(NAME e2e_cli_vm
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/e2e/run_e2e.sh
            $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugiVm> ${CMAKE_CURRENT_SOURCE_DIR}/e2e)
set_tests_properties(e2e_cli_vm PROPERTIES LABELS "e2e" TIMEOUT 180)

# El depurador (docs/vm/DEBUG.md): puntos de parada, pasos y valores.
add_test(NAME Debugger COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/debug/debug.py $<TARGET_FILE:kintsugictl>)
set_tests_properties(Debugger PROPERTIES LABELS "e2e" TIMEOUT 180)

# --- JIT: misma salida con y sin JIT (docs/implementation/jit.md) ---------
# Cada script con KINTSUGI_JIT=off y =always. Para incluir los programas de
# velocidad: tests/jit/run_diff.sh <ctl> ... tests/rendimiento
add_test(NAME jit_diferencial
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/jit/run_diff.sh $<TARGET_FILE:kintsugictl>
            ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje
            ${CMAKE_CURRENT_SOURCE_DIR}/jit ${CMAKE_CURRENT_SOURCE_DIR}/jit/errores
            ${CMAKE_CURRENT_SOURCE_DIR}/rendimiento)
set_tests_properties(jit_diferencial PROPERTIES LABELS "e2e" TIMEOUT 600
    ENVIRONMENT "SDL_VIDEODRIVER=dummy;TRAMA_FRAMES=3;PRIMES_LIMIT=40000;${PLUGINS_DE_PRUEBA}")

# Las mismas con el recolector de ciclos cada 100 objetos: no debe cambiar nada.
add_test(NAME language_collect
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/run_lenguaje.sh
            $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje)
set_tests_properties(language_collect PROPERTIES LABELS "e2e" TIMEOUT 300
    ENVIRONMENT "KINTSUGI_COLLECT_EVERY=100")

# Casos de borde con todos los bucles en código máquina (tests/jit/casos.pz).
add_test(NAME jit_casos
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/run_lenguaje.sh
            $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/jit)
set_tests_properties(jit_casos PROPERTIES LABELS "e2e" TIMEOUT 120
    ENVIRONMENT "KINTSUGI_JIT=always")

# --- Ejemplos del lenguaje: deben ejecutarse sin errores -------------------
add_test(NAME ejemplos_lenguaje
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/run_ejemplos.sh
            ${CMAKE_SOURCE_DIR}/examples/language $<TARGET_FILE:kintsugictl>)
set_tests_properties(ejemplos_lenguaje PROPERTIES
    ENVIRONMENT "PRIMES_LIMIT=40000"   # con sanitizers, 400000 ocupa todos los núcleos
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR} LABELS "e2e" TIMEOUT 120)

# Los scripts de prueba fallan si el programa se cae o avisa un sanitizer.
add_test(NAME PruebasDetectanCaidas
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/herramientas/crashes.sh ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(PruebasDetectanCaidas PROPERTIES LABELS "e2e" TIMEOUT 60)

set(EJEMPLOS_DIR ${CMAKE_SOURCE_DIR}/examples)

# kintsugictl init: crea lo mismo que examples/project y no sobrescribe.
add_test(NAME ProyectoInit
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/proyecto/run_init.sh $<TARGET_FILE:kintsugictl> ${EJEMPLOS_DIR}/project)
set_tests_properties(ProyectoInit PROPERTIES LABELS "e2e" TIMEOUT 120)


# --- Demonio, bytecode y herramientas (sin ventanas) ------------------------
# Las órdenes del demonio de kintsugictl con un demonio de prueba (--data temporal y polkit falso).
add_test(NAME demonio
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/demonio/run.sh
            $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
            ${CMAKE_CURRENT_SOURCE_DIR}/demonio)
set_tests_properties(demonio PROPERTIES LABELS "e2e" TIMEOUT 180 ENVIRONMENT "${PLUGINS_DE_PRUEBA}")
# Lo que corre como root no lleva la VM.
add_test(NAME InstallerLinks
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/demonio/installer_links.sh $<TARGET_FILE:kintsugi-installer>)
set_tests_properties(InstallerLinks PROPERTIES LABELS "e2e" TIMEOUT 30 SKIP_RETURN_CODE 77)
# Lo que no cabe en run.sh, en Python (tests/demonio/checks): el protocolo orden
# a orden, el demonio de otra máquina, conectarse con un código, las esperas y los datos tras reiniciar.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    foreach(check protocol remote connect waits module_data control)
        add_test(NAME daemon_${check}
            COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/${check}.py
                    $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>)
        set_tests_properties(daemon_${check} PROPERTIES LABELS "e2e" TIMEOUT 180 SKIP_RETURN_CODE 77
            ENVIRONMENT "${PLUGINS_DE_PRUEBA}")
    endforeach()
    # Emparejar con un código: kintsugid viendo a la pasarela como otro usuario (two_users.c).
    add_executable(kintsugid_two_users demonio/two_users.c $<TARGET_OBJECTS:kintsugid>)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_package(PkgConfig)
    if(PkgConfig_FOUND)
        pkg_check_modules(DBUS IMPORTED_TARGET dbus-1)
    endif()
    target_link_libraries(kintsugid_two_users PRIVATE kintsugi_vm OpenSSL::Crypto $<TARGET_NAME_IF_EXISTS:PkgConfig::DBUS>)
    target_link_options(kintsugid_two_users PRIVATE -Wl,--wrap=getsockopt)
    add_test(NAME daemon_pairing
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/pairing.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # Que otro equipo pida el código y lo enseñe un módulo (remote offer, pair-request).
    add_test(NAME daemon_requests
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/requests.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # Qué puede cada equipo (access.json, kintsugictl access) y audit.log.
    add_test(NAME daemon_access
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/access.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # Administrar desde otro equipo (admin change, kintsugi-installer serve).
    add_test(NAME daemon_admin
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/admin.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # Las cuentas de Linux y añadir usuarios desde otro equipo (kintsugictl users, access-user-*).
    add_test(NAME daemon_users
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/users.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # Los archivos de las carpetas compartidas (daemon.files, kintsugictl access share).
    add_test(NAME daemon_files
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/files.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # Cómo está el equipo, sin cambiar nada (daemon.system, system.view).
    add_test(NAME daemon_system
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/system.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users> $<TARGET_FILE:test_system>)
    # Apps en la pantalla (daemon.screen, kintsugi-installer screen).
    add_test(NAME daemon_screen
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/screen.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # Una terminal para otro equipo (terminal open, kintsugictl remote terminal, kintsugi-installer terminal).
    add_test(NAME daemon_terminal
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/terminal.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>
                $<TARGET_FILE:kintsugid_two_users>)
    # kintsugi-installer gateway-..., con un sistema de mentira en una carpeta.
    add_test(NAME daemon_gateway_setup
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/demonio/checks/gateway_setup.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugi-installer>)
    set_tests_properties(daemon_pairing daemon_requests daemon_access daemon_admin daemon_users daemon_files daemon_system daemon_screen daemon_terminal daemon_gateway_setup PROPERTIES LABELS "e2e" TIMEOUT 180 SKIP_RETURN_CODE 77
        ENVIRONMENT "${PLUGINS_DE_PRUEBA}")
endif()
# Lo que compila el compilador pasa el verificador; un .kbc roto o de otra versión no se ejecuta.
add_test(NAME BytecodeVerificado
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/verificador/run.sh $<TARGET_FILE:kintsugictl>
            $<TARGET_FILE:test_verify> ${CMAKE_SOURCE_DIR} $<TARGET_FILE:kintsugiVm>)
set_tests_properties(BytecodeVerificado PROPERTIES LABELS "e2e" TIMEOUT 300 ENVIRONMENT "${PLUGINS_DE_PRUEBA}")
# kintsugictl check y test (ctl/dev.pz) y lib/test.pz.
add_test(NAME Herramientas
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/herramientas/run.sh $<TARGET_FILE:kintsugictl>)
set_tests_properties(Herramientas PROPERTIES LABELS "e2e" TIMEOUT 180)
# kintsugictl module (ctl/module.pz): módulos que solo ven sus carpetas.
add_test(NAME ModuleFolders
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/modules/run.sh $<TARGET_FILE:kintsugictl> $<TARGET_FILE:greeter_first> greeter)
set_tests_properties(ModuleFolders PROPERTIES LABELS "e2e" TIMEOUT 180)
# fs: info, real, rename, temp_dir, write con {mode} y remove_all (kit/vm/plugins/fs_manage.c).
add_test(NAME FsManage
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/fs/run.sh $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/fs)
set_tests_properties(FsManage PROPERTIES LABELS "e2e" TIMEOUT 120)
# El .kbc no lleva nada de la carpeta donde se compila. El mismo script compara
# dos kintsugictl distintos (para reorganizar el compilador): cómo, en él.
if(Python3_Interpreter_FOUND)
    add_test(NAME CompilerReproducible
        COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/compiler/same_bytecode.py
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugictl>)
    set_tests_properties(CompilerReproducible PROPERTIES LABELS "e2e" TIMEOUT 180)
endif()
# Avisos del compilador: nombres que no existen, con sugerencia.
add_test(NAME AvisosNombres
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/avisos/run.sh $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/avisos)
set_tests_properties(AvisosNombres PROPERTIES LABELS "e2e" TIMEOUT 60 ENVIRONMENT "${PLUGINS_DE_PRUEBA}")
# Descriptores de plugins y KINTSUGI_PLUGIN_PATH, con un plugin de prueba
# compilado varias veces (dicen cuál son): global da una función sin módulo y old
# es de una versión anterior del SDK.
set(GREETER_DIR ${CMAKE_CURRENT_BINARY_DIR}/plugins)
foreach(cual first second global old)
    add_library(greeter_${cual} MODULE plugins/greeter.c)
    target_link_libraries(greeter_${cual} PRIVATE kintsugi_vm)
    target_compile_definitions(greeter_${cual} PRIVATE GREETING="${cual}")
    set_target_properties(greeter_${cual} PROPERTIES OUTPUT_NAME ${cual}
        LIBRARY_OUTPUT_DIRECTORY ${GREETER_DIR})
endforeach()
add_test(NAME PluginDescriptors
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/plugins/run.sh $<TARGET_FILE:kintsugictl>
            $<TARGET_FILE:kintsugiVm> $<TARGET_FILE:kintsugid>
            ${CMAKE_CURRENT_SOURCE_DIR}/plugins ${GREETER_DIR} $<TARGET_FILE:kintsugi-installer>)
set_tests_properties(PluginDescriptors PROPERTIES LABELS "e2e" TIMEOUT 180)
target_compile_definitions(greeter_global PRIVATE GLOBAL)
target_compile_definitions(greeter_old PRIVATE API_VERSION=2)
# vm.run: si matan al que lo lanzó, el proceso hijo no se queda girando.
add_test(NAME VmRunHuerfano
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/e2e/vm_run_orphan.sh $<TARGET_FILE:kintsugictl>)
set_tests_properties(VmRunHuerfano PROPERTIES LABELS "e2e" TIMEOUT 60)
# vm.run: un programa que cierra su salida no para las demás esperas.
add_test(NAME VmRunExit
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/lenguaje/vm_run_exit.sh $<TARGET_FILE:kintsugictl>)
set_tests_properties(VmRunExit PROPERTIES LABELS "e2e" TIMEOUT 60)
# La biblioteca neural (lib/neural): fórmulas, reloj y archivos ONNX.
add_test(NAME Neural COMMAND kintsugictl test ${CMAKE_CURRENT_SOURCE_DIR}/neural)
set_tests_properties(Neural PROPERTIES LABELS "e2e" TIMEOUT 120 ENVIRONMENT "NEURAL_TMP=${CMAKE_CURRENT_BINARY_DIR};XDG_RUNTIME_DIR=${CMAKE_CURRENT_BINARY_DIR}")
# --- Velocidad (solo en release: con sanitizers los tiempos no dicen nada) ---
# Comprueba los resultados de tests/rendimiento; los tiempos solo se muestran.
# Para medir: tests/rendimiento/medir.sh [repeticiones]
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_test(NAME rendimiento
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/rendimiento/medir.sh 1)
    set_tests_properties(rendimiento PROPERTIES
        ENVIRONMENT "KINTSUGI_CLI=$<TARGET_FILE:kintsugictl>;KINTSUGI_VM=$<TARGET_FILE:kintsugiVm>"
        LABELS "rendimiento" TIMEOUT 600)
endif()

# --- Shell interactiva (kintsugictl sin archivos) ---------------------------
add_test(NAME shell
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/shell/run_shell.sh
            $<TARGET_FILE:kintsugictl> ${CMAKE_CURRENT_SOURCE_DIR}/shell)
set_tests_properties(shell PROPERTIES
    LABELS "e2e" TIMEOUT 60)

# Las pruebas que solo miran un texto (PASS_REGULAR_EXPRESSION) no ven el código
# de salida: un aviso de un sanitizer las hace fallar igual.
get_property(todas DIRECTORY PROPERTY TESTS)
set_property(TEST ${todas} APPEND PROPERTY FAIL_REGULAR_EXPRESSION
    "(Address|Leak|Thread|Memory|UndefinedBehavior)Sanitizer")

# kintsugictl init --plugin: el plugin de la plantilla se compila con el SDK de
# esta carpeta de compilación y pasa su prueba.
add_test(NAME NewPlugin
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/plugins/new_plugin.sh $<TARGET_FILE:kintsugictl>
            ${CMAKE_BINARY_DIR} ${CMAKE_COMMAND} ${CMAKE_C_COMPILER})
set_tests_properties(NewPlugin PROPERTIES LABELS "e2e" TIMEOUT 120)
