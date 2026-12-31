# Plugin Main - Sistema de Waiters y Funciones Básicas
cmake_minimum_required(VERSION 3.20)

# Archivos fuente del plugin (usando nuevo sistema kfn_*)
set(MAIN_PLUGIN_SOURCES
    main.c               # Nuevo sistema kfn_* con auto-detección
    src/waiter_time.c
    src/waiter_file.c
)

# Crear biblioteca compartida
add_library(main SHARED ${MAIN_PLUGIN_SOURCES})

# Directorios de includes
target_include_directories(main PRIVATE 
    ${CMAKE_SOURCE_DIR}/kit/vm/include
    include  # Headers locales del plugin
)

# Linkear con bibliotecas necesarias
target_link_libraries(main 
    kintsugi_vm
    m
)

# Opciones de compilación (optimizadas)
target_compile_options(main PUBLIC 
    -fPIC
    -O3                      # Optimización máxima
    -march=native            # Optimizar para CPU actual
    -flto                    # Link-time optimization
    -ffast-math              # Matemáticas más rápidas
    -funroll-loops           # Desenrollar loops
    -finline-functions       # Inline agresivo
)

# Link-time optimization
set_target_properties(main PROPERTIES
    INTERPROCEDURAL_OPTIMIZATION TRUE
)

# Directorio de salida
set_target_properties(main PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
    VERSION 1.0.0
    SOVERSION 1
)

# Instalar plugin
install(TARGETS main
    LIBRARY DESTINATION lib/kintsugi/plugins
)
