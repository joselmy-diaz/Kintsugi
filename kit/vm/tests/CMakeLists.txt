
function(add_linked_test name src)
    add_executable(${name} ${src})
    target_link_libraries(${name} PRIVATE kintsugi_vm)
    add_test(NAME ${name} COMMAND ${name})
endfunction()


# Test con soporte para libelf
add_executable(bytecoreTest bytecoreTest.c)
target_link_libraries(bytecoreTest PRIVATE kintsugi_vm elf)
add_test(NAME bytecoreTest COMMAND bytecoreTest)
# Varias VMs a la vez en el scheduler
add_linked_test(test_phase0_scheduler test_phase0_scheduler.c)
# Fase 14.5: waiters entre hilos (resultado compartido, cancelación, apagado)
add_linked_test(test_waiter test_waiter.c)
# Quitar una VM mientras se ejecuta; las respuestas tardías del demonio
add_linked_test(test_scheduler_detach test_scheduler_detach.c)
add_linked_test(test_client test_client.c)
# Lo que contesta la red al buscar equipos (src/remoto/buscar.c)
add_linked_test(test_nearby test_nearby.c)
target_sources(test_nearby PRIVATE ../src/remoto/buscar.c)
target_include_directories(test_nearby PRIVATE ../src/remoto)
# Números fuera de rango sin UB: json_parse (1e999) y utils/num_cast.h
add_linked_test(test_num_cast test_num_cast.c)
target_link_libraries(test_num_cast PRIVATE m)
# Verificador de bytecode (src/verify.c): programas hechos a mano. Con los
# .kbc de verdad lo prueba BytecodeVerificado (tests/verificador).
add_linked_test(test_verify test_verify.c)
# Las directivas de un .pz (src/directives.c)
add_linked_test(test_directives test_directives.c)
# Qué puede cada equipo: access.json (src/demonio/acceso.c)
add_linked_test(test_access test_access.c)
# Los archivos de una carpeta compartida, sin salir de ella (src/demonio/archivos.c)
add_linked_test(test_files test_files.c)
# Cómo está el equipo (src/demonio/sistema.c), con uno de mentira en una carpeta
add_linked_test(test_system test_system.c)
target_sources(test_system PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src/demonio/sistema.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/demonio/sistema_systemd.c)
if(DBUS_FOUND)
    target_link_libraries(test_system PRIVATE PkgConfig::DBUS)
    target_compile_definitions(test_system PRIVATE KINTSUGI_CON_DBUS=1)
endif()
# base64, el de las firmas de los tokens, contra el de OpenSSL
add_linked_test(test_base64 test_base64.c)
target_link_libraries(test_base64 PRIVATE OpenSSL::Crypto)
# El demonio limitado a sus carpetas (src/demonio/confinar.c)
add_executable(test_confinar test_confinar.c ${CMAKE_CURRENT_SOURCE_DIR}/../src/demonio/confinar.c)
target_include_directories(test_confinar PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
add_test(NAME test_confinar COMMAND test_confinar)
