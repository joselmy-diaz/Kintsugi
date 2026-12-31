# kintsugictl: el cliente. Un lanzador en C (ctl/src/, ctl/include/) que ejecuta
# ctl/ctl.pz, metido en el binario con la plantilla de init (ctl/template/).
# Lo incluye el CMakeLists.txt de la raíz: el binario queda en
# out/build/<preset>/kintsugictl.

# kintsugi-compile: compila .pz durante el build (ctl.pz, daemon.pz y dev.pz), para
# no compilarlos cada vez que se ejecutan. No se instala.
add_executable(kintsugi-compile ${CMAKE_SOURCE_DIR}/ctl/src/compile_tool.c)
target_include_directories(kintsugi-compile PRIVATE ${CMAKE_SOURCE_DIR}/ctl/include ${CMAKE_BINARY_DIR})
target_link_libraries(kintsugi-compile PRIVATE kintsugi_vm Interpreter DataCore ${CMAKE_DL_LIBS})

# ctl.pz compilado con los archivos que importa (ctl/*.pz); los errores dicen
# el archivo y la línea, con su .map.
set(CTL_BUILT_DIR ${CMAKE_BINARY_DIR}/generated/ctl)
file(GLOB CTL_CLI_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/ctl/*.pz)
list(REMOVE_ITEM CTL_CLI_SOURCES ${CMAKE_SOURCE_DIR}/ctl/daemon.pz ${CMAKE_SOURCE_DIR}/ctl/menu.pz
     ${CMAKE_SOURCE_DIR}/ctl/app_files.pz ${CMAKE_SOURCE_DIR}/ctl/changes.pz ${CMAKE_SOURCE_DIR}/ctl/dev.pz
     ${CMAKE_SOURCE_DIR}/ctl/module.pz ${CMAKE_SOURCE_DIR}/ctl/plugin.pz
     ${CMAKE_SOURCE_DIR}/ctl/connect.pz ${CMAKE_SOURCE_DIR}/ctl/remote_connect.pz
     ${CMAKE_SOURCE_DIR}/ctl/access.pz ${CMAKE_SOURCE_DIR}/ctl/users.pz)
add_custom_command(
    OUTPUT ${CTL_BUILT_DIR}/ctl.kbc ${CTL_BUILT_DIR}/ctl.kbc.map
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CTL_BUILT_DIR}
    COMMAND kintsugi-compile ${CMAKE_SOURCE_DIR}/ctl/ctl.pz ${CTL_BUILT_DIR}/ctl.kbc
    DEPENDS kintsugi-compile ${CTL_CLI_SOURCES}
    COMMENT "Compilando ctl/ctl.pz"
    VERBATIM
)
# Programas aparte, que solo se cargan cuando se pide una de sus órdenes; van
# compilados dentro del binario como ctl.pz:
#   daemon.pz  las órdenes del demonio (kintsugictl status, install...), con menu.pz, app_files.pz y changes.pz
#   dev.pz     las de desarrollo (kintsugictl check, test)
#   module.pz  los módulos con carpetas (kintsugictl module)
#   plugin.pz  qué biblioteca da cada módulo (kintsugictl plugin)
#   access.pz  qué puede cada equipo que entra por la pasarela (kintsugictl access)
#   users.pz   las cuentas de Linux de este equipo (kintsugictl users)
#   remote_connect.pz  emparejarse con otro equipo (kintsugictl remote connect), con connect.pz
#   remote_renew.pz  renovar desde aquí el certificado de otro equipo (kintsugictl remote renew)
#   remote_search.pz  buscar equipos y pedirles un código (kintsugictl remote search, remote ask), con connect.pz
#   remote_terminal.pz  una terminal de otro equipo en esta (kintsugictl remote terminal)
set(CTL_TOOLS_BUILT)
set(CTL_TOOL_daemon_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/menu.pz ${CMAKE_SOURCE_DIR}/ctl/app_files.pz
    ${CMAKE_SOURCE_DIR}/ctl/changes.pz)   # lo que importa daemon.pz
set(CTL_TOOL_dev_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/new_plugin.pz)   # lo que importa dev.pz
set(CTL_TOOL_module_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOL_plugin_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOL_access_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOL_users_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOL_remote_connect_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/connect.pz ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOL_remote_renew_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOL_remote_search_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/connect.pz ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOL_remote_terminal_IMPORTS ${CMAKE_SOURCE_DIR}/ctl/messages.pz)
set(CTL_TOOLS daemon dev module plugin access users remote_connect remote_renew remote_search remote_terminal)
foreach(tool ${CTL_TOOLS})
    add_custom_command(
        OUTPUT ${CTL_BUILT_DIR}/${tool}.kbc ${CTL_BUILT_DIR}/${tool}.kbc.map
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CTL_BUILT_DIR}
        COMMAND kintsugi-compile ${CMAKE_SOURCE_DIR}/ctl/${tool}.pz ${CTL_BUILT_DIR}/${tool}.kbc ${tool}.pz
        DEPENDS kintsugi-compile ${CMAKE_SOURCE_DIR}/ctl/${tool}.pz ${CTL_TOOL_${tool}_IMPORTS}
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/ctl   # sus !# import, desde aquí
        COMMENT "Compilando ctl/${tool}.pz"
        VERBATIM
    )
    list(APPEND CTL_TOOLS_BUILT ${CTL_BUILT_DIR}/${tool}.kbc ${CTL_BUILT_DIR}/${tool}.kbc.map)
endforeach()

# Dentro del binario (ctl_files.c): la plantilla de init (ctl/template/) y
# ctl.pz, daemon.pz y dev.pz ya compilados (con KINTSUGI_CTL_DIR se lee y compila el ctl.pz de esa
# carpeta).
set(CTL_CLI_DIR ${CMAKE_SOURCE_DIR}/ctl/template)
set(CTL_PLUGIN_DIR ${CMAKE_SOURCE_DIR}/ctl/template_plugin)   # init --plugin
file(GLOB_RECURSE CTL_CLI_FILES CONFIGURE_DEPENDS ${CTL_CLI_DIR}/* ${CTL_PLUGIN_DIR}/*)
set(CTL_FILES_C ${CMAKE_BINARY_DIR}/generated/ctl_files.c)
add_custom_command(
    OUTPUT ${CTL_FILES_C}
    COMMAND ${CMAKE_COMMAND} -DCLI_DIR=${CTL_CLI_DIR} -DPREFIX=template/ -DPLUGIN_DIR=${CTL_PLUGIN_DIR} -DEXTRA_DIR=${CTL_BUILT_DIR}
            -DOUT=${CTL_FILES_C} -P ${CMAKE_SOURCE_DIR}/ctl/embed_cli.cmake
    DEPENDS ${CTL_CLI_FILES} ${CTL_BUILT_DIR}/ctl.kbc ${CTL_BUILT_DIR}/ctl.kbc.map
            ${CTL_TOOLS_BUILT}
            ${CMAKE_SOURCE_DIR}/ctl/embed_cli.cmake
    COMMENT "Metiendo ctl/ (la plantilla de init, ctl.pz, daemon.pz y dev.pz compilados) en kintsugictl"
    VERBATIM
)

add_executable(kintsugictl
    ${CTL_FILES_C}
    ${CMAKE_SOURCE_DIR}/ctl/src/main.c
    ${CMAKE_SOURCE_DIR}/ctl/src/parent_watch.c     # los procesos de vm.run terminan con su padre
    ${CMAKE_SOURCE_DIR}/ctl/src/ctl_module.c
    ${CMAKE_SOURCE_DIR}/ctl/src/runner.c
    ${CMAKE_SOURCE_DIR}/ctl/src/shell.c
    ${CMAKE_SOURCE_DIR}/ctl/src/vm_runner.c
    ${CMAKE_SOURCE_DIR}/ctl/src/debugger.c        # kintsugictl debug
    ${CMAKE_SOURCE_DIR}/ctl/src/terminal.c
    ${CMAKE_SOURCE_DIR}/ctl/src/plugin_choice.c        # qué biblioteca da cada módulo (kintsugictl plugin)
    ${CMAKE_SOURCE_DIR}/ctl/src/logo.c
    ${CMAKE_SOURCE_DIR}/ctl/src/confine.c         # kintsugictl module: un proceso que solo ve unas carpetas
)
set_target_properties(kintsugictl PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(kintsugictl PRIVATE ${CMAKE_SOURCE_DIR}/ctl/include ${CMAKE_BINARY_DIR})
target_link_libraries(kintsugictl PRIVATE kintsugi_vm Interpreter DataCore ${CMAKE_DL_LIBS})
target_compile_definitions(kintsugictl PRIVATE KINTSUGI_PREFIJO="${CMAKE_INSTALL_PREFIX}")
# libedit (opcional): historial y edición de línea en la shell interactiva. No readline,
# que es GPL y no se puede repartir con la licencia de Kintsugi.
find_library(EDIT_LIB edit)
find_path(EDIT_INCLUDE editline/readline.h)
if(EDIT_LIB AND EDIT_INCLUDE)
    target_link_libraries(kintsugictl PRIVATE ${EDIT_LIB})
    target_include_directories(kintsugictl PRIVATE ${EDIT_INCLUDE})
    target_compile_definitions(kintsugictl PRIVATE KINTSUGI_EDITLINE=1)
endif()
install(TARGETS kintsugictl RUNTIME DESTINATION bin)

# Al instalar encima de una versión anterior: se borran los archivos que ya no
# se instalan (nombres viejos del cliente, la herramienta demonio, que ahora
# está dentro de kintsugictl, y
# plugins que ya no existen; la VM carga todos los .so de su carpeta). Solo
# estas rutas exactas, dentro del prefijo (y de DESTDIR, si lo hay).
install(CODE [[
    foreach(_viejo
            bin/ctl
            bin/kintsugiCli
            lib/kintsugi/kintsugi-instalador
            bin/demonio
            lib/kintsugi/demonio.pz
            lib/kintsugi/demonio.kbc
            lib/kintsugi/demonio.kbc.map
            lib/kintsugi/plugins/libdemonio.so
            lib/kintsugi/plugins/libpeers.so)
        set(_ruta "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${_viejo}")
        if(EXISTS "${_ruta}" OR IS_SYMLINK "${_ruta}")
            message(STATUS "Removing (old version): ${_ruta}")
            file(REMOVE "${_ruta}")
        endif()
    endforeach()
]])
