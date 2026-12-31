# El SDK de Kintsugi: con lo que otros proyectos compilan
# sus plugins, sin el código de Kintsugi. Explicación: docs/vm/SDK.md.
#
#   find_package(Kintsugi CONFIG)   con -DKintsugi_DIR=<carpeta de compilación>,
#                                   o el instalado (lib/cmake/Kintsugi)
#
# Da Kintsugi::plugin y las rutas de los programas (para probar los plugins).
set(KINTSUGI_SDK_VM_HEADERS
    kintsugi_sdk.h kintsugi_calls.h kintsugi_plugin_api.h kintsugi_vm_api.h
    waiter.h waiter_easy.h vm_log.h utils/base64.h utils/num_cast.h utils/string_utils.h)
get_target_property(_datacore_dir DataCore SOURCE_DIR)
file(GLOB _datacore_headers CONFIGURE_DEPENDS ${_datacore_dir}/include/*.h)

# Copia en la carpeta de compilación: solo lo público, para que un plugin no
# dependa sin querer de una cabecera interna.
set(_sdk ${CMAKE_BINARY_DIR}/sdk/include)
set(_sdk_outputs)
function(_kintsugi_sdk_header from to)
    add_custom_command(OUTPUT ${_sdk}/${to}
        COMMAND ${CMAKE_COMMAND} -E copy ${from} ${_sdk}/${to}
        DEPENDS ${from} VERBATIM)
    get_filename_component(_folder ${to} DIRECTORY)
    install(FILES ${from} DESTINATION include/kintsugi/${_folder})
    set(_sdk_outputs ${_sdk_outputs} ${_sdk}/${to} PARENT_SCOPE)
endfunction()
foreach(_header ${KINTSUGI_SDK_VM_HEADERS})
    _kintsugi_sdk_header(${CMAKE_CURRENT_SOURCE_DIR}/include/${_header} ${_header})
endforeach()
foreach(_header ${_datacore_headers})
    get_filename_component(_name ${_header} NAME)
    _kintsugi_sdk_header(${_header} ${_name})
endforeach()
add_custom_target(kintsugi_sdk ALL DEPENDS ${_sdk_outputs})

# KintsugiConfig.cmake: uno con las rutas de esta carpeta de compilación y otro
# con las de la instalación (relativas a donde esté).
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/include/kintsugi_plugin_api.h _api REGEX "define KINTSUGI_PLUGIN_API_VERSION")
string(REGEX MATCH "[0-9]+$" SDK_API_VERSION "${_api}")
set(SDK_VALUE_MODEL ${KINTSUGI_VALUE_MODEL})
set(SDK_SANITIZER "${KINTSUGI_SANITIZER}")
set(SDK_PREFIX "")
set(SDK_INCLUDE ${_sdk})
set(SDK_LIBRARY ${CMAKE_CURRENT_BINARY_DIR}/libkintsugi_vm.so)
set(SDK_CTL ${CMAKE_BINARY_DIR}/kintsugictl)
set(SDK_VM ${CMAKE_CURRENT_BINARY_DIR}/kintsugiVm)
set(SDK_DAEMON ${CMAKE_CURRENT_BINARY_DIR}/kintsugid)
set(SDK_INSTALLER ${CMAKE_CURRENT_BINARY_DIR}/kintsugi-installer)
set(SDK_PLUGINS ${CMAKE_BINARY_DIR}/plugins)
configure_file(cmake/KintsugiConfig.cmake.in ${CMAKE_BINARY_DIR}/KintsugiConfig.cmake @ONLY)

set(SDK_PREFIX "get_filename_component(_kintsugi_prefix \"\${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)")
set(SDK_INCLUDE "\${_kintsugi_prefix}/include/kintsugi")
set(SDK_LIBRARY "\${_kintsugi_prefix}/lib/libkintsugi_vm.so")
set(SDK_CTL "\${_kintsugi_prefix}/bin/kintsugictl")
set(SDK_VM "\${_kintsugi_prefix}/bin/kintsugiVm")
set(SDK_DAEMON "\${_kintsugi_prefix}/bin/kintsugid")
set(SDK_INSTALLER "\${_kintsugi_prefix}/lib/kintsugi/kintsugi-installer")
set(SDK_PLUGINS "\${_kintsugi_prefix}/lib/kintsugi/plugins")
configure_file(cmake/KintsugiConfig.cmake.in ${CMAKE_BINARY_DIR}/sdk/install/KintsugiConfig.cmake @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/sdk/install/KintsugiConfig.cmake DESTINATION lib/cmake/Kintsugi)
