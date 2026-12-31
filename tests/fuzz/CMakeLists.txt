# Fuzzing permanente (docs/implementation/seguridad-memoria.md, fase 1). Solo
# con KINTSUGI_FUZZ (preset fuzz). Cada prueba corre KINTSUGI_FUZZ_SECONDS
# para detectar regresiones; las rondas largas se lanzan a mano (README.md).

set(KINTSUGI_FUZZ_SECONDS 30 CACHE STRING "Segundos que corre cada prueba de fuzzing")
math(EXPR fuzz_timeout "${KINTSUGI_FUZZ_SECONDS} * 3 + 120")

# --- libFuzzer: un harness por entrada y su corpus guardado -------------------
# El corpus de la carpeta del código no se toca: lo nuevo que encuentra va a
# la carpeta de compilación (la primera que se le pasa).
function(kintsugi_fuzzer name)
    add_executable(${name} ${name}.c)
    target_link_options(${name} PRIVATE -fsanitize=fuzzer)
    target_link_libraries(${name} PRIVATE ${ARGN})
    set(work ${CMAKE_CURRENT_BINARY_DIR}/corpus_${name})
    file(MAKE_DIRECTORY ${work})
    string(REPLACE "fuzz_" "" corpus ${name})
    set(semillas ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${corpus})
    if(corpus STREQUAL "compile")   # los .pz de las pruebas como semillas
        set(semillas ${CMAKE_SOURCE_DIR}/tests/lenguaje)
    endif()
    # Lo que hace caer al harness queda en crash_<nombre>/ (o timeout-*, oom-*).
    set(artefactos ${CMAKE_CURRENT_BINARY_DIR}/crash_${name}/)
    file(MAKE_DIRECTORY ${artefactos})
    add_test(NAME ${name}
        COMMAND ${name} -max_total_time=${KINTSUGI_FUZZ_SECONDS} -timeout=10 -rss_limit_mb=4096
                -artifact_prefix=${artefactos}
                -print_final_stats=1 ${work} ${semillas})
    set_tests_properties(${name} PROPERTIES LABELS "fuzz" TIMEOUT ${fuzz_timeout})
endfunction()

kintsugi_fuzzer(fuzz_json kintsugi_vm)
# Compilador en memoria (más rápido que fuzz_pz, que lanza un proceso por
# entrada), cargador de .kbc (sin ejecutarlo: eso es fuzz_kbc) y .kbc.map.
kintsugi_fuzzer(fuzz_compile kintsugi_vm Interpreter DataCore)
target_include_directories(fuzz_compile PRIVATE ${CMAKE_SOURCE_DIR}/ctl/include ${CMAKE_BINARY_DIR})
kintsugi_fuzzer(fuzz_bytecode kintsugi_vm)
kintsugi_fuzzer(fuzz_debugmap kintsugi_vm)
# access.json (kit/vm/src/demonio/acceso.c): lo leen el demonio y, como root, el instalador.
kintsugi_fuzzer(fuzz_access kintsugi_vm)
# Las rutas de daemon.files: nada fuera de la carpeta compartida.
kintsugi_fuzzer(fuzz_files kintsugi_vm)
# WebSocket del cliente remoto (kit/vm/src/remoto/websocket.c). El de la pasarela,
# en KintsugiGateway/tests/fuzz.
kintsugi_fuzzer(fuzz_remote kintsugi_remoto)

# --- Caja negra: procesos enteros con entradas mutadas ------------------------
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_FOUND)
    message(WARNING "Sin python3 no se registran los fuzzers del demonio, .kbc y .pz")
    return()
endif()

# Protocolo del demonio por el socket.
add_test(NAME fuzz_daemon
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/fuzz_daemon.py ${KINTSUGI_FUZZ_SECONDS}
            ${CMAKE_CURRENT_BINARY_DIR}/daemon $<TARGET_FILE:kintsugid> $<TARGET_FILE:kintsugictl>
            $<TARGET_FILE:kintsugi-installer>)

# .kbc mutados en kintsugiVm y .pz mutados en kintsugictl.
foreach(modo kbc pz)
    add_test(NAME fuzz_${modo}
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/run_proc.sh ${modo} ${KINTSUGI_FUZZ_SECONDS}
                $<TARGET_FILE:kintsugictl> $<TARGET_FILE:kintsugiVm>
                ${CMAKE_SOURCE_DIR}/tests/lenguaje ${CMAKE_CURRENT_BINARY_DIR}/${modo})
endforeach()
set(fuzz_cajas fuzz_daemon fuzz_kbc fuzz_pz)

# Varios a la vez se quitan la CPU (los de procesos usan todos los núcleos).
set_tests_properties(${fuzz_cajas} PROPERTIES LABELS "fuzz" TIMEOUT ${fuzz_timeout} RUN_SERIAL TRUE)
