# Lista de plugins simples (un solo archivo)
set(SIMPLE_PLUGINS
    admin.c
    console.c
    daemon.c
    fs.c
    math.c
    parallel.c
    vm.c
)

# Compilar plugins simples
foreach(PLUGIN ${SIMPLE_PLUGINS})
    get_filename_component(PLUGIN_NAME ${PLUGIN} NAME_WE)

    add_library(${PLUGIN_NAME} SHARED ${PLUGIN})
    target_include_directories(${PLUGIN_NAME} PRIVATE 
        ../include
    )
    target_link_libraries(${PLUGIN_NAME} kintsugi_vm)

    # -fPIC es obligatorio en plugins
    target_compile_options(${PLUGIN_NAME} PUBLIC -fPIC)


    # Donde se guardan los .so generados
    set_target_properties(${PLUGIN_NAME} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
    )
    install(TARGETS ${PLUGIN_NAME} LIBRARY DESTINATION lib/kintsugi/plugins)
endforeach()

target_link_libraries(math m)
# fs: lo que no es leer, escribir ni listar, aparte
target_sources(fs PRIVATE fs_manage.c)
# daemon: también el demonio de otra máquina (kit/vm/src/remoto: cliente de kintsugi-gateway)
target_link_libraries(daemon kintsugi_remoto)
target_sources(daemon PRIVATE ../src/remoto/guardados.c)
# admin: administrar el demonio desde kintsugictl (ctl/daemon.pz)
target_link_libraries(admin kintsugi_remoto)
# y conectarse a otra máquina con un código (ctl/connect.pz)
target_sources(admin PRIVATE admin_pair.c ../src/remoto/guardados.c)
target_compile_definitions(admin PRIVATE KINTSUGI_PREFIJO="${CMAKE_INSTALL_PREFIX}")

# ffi: funciones de bibliotecas C desde los scripts (solo si está libffi)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBFFI QUIET IMPORTED_TARGET libffi)
endif()
if(LIBFFI_FOUND)
    add_library(ffi SHARED ffi.c)
    target_include_directories(ffi PRIVATE ../include)
    target_link_libraries(ffi kintsugi_vm PkgConfig::LIBFFI ${CMAKE_DL_LIBS})
    target_compile_options(ffi PUBLIC -fPIC)
    # libkffi.so: "libffi.so" chocaría con la biblioteca del sistema
    set_target_properties(ffi PROPERTIES OUTPUT_NAME kffi LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins")
    install(TARGETS ffi LIBRARY DESTINATION lib/kintsugi/plugins)
else()
    message(STATUS "libffi no encontrada: el plugin ffi no se compila")
endif()

# Agregar subdirectorios de plugins complejos
add_subdirectory(main)

