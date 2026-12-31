# sljit (https://github.com/zherczeg/sljit): el generador de código del JIT
# (docs/implementation/jit.md, fase 2). Deja el objetivo `kintsugi_sljit`.
#
# Se trae con FetchContent en una versión fija. Sin red:
# -DFETCHCONTENT_SOURCE_DIR_SLJIT=/ruta/a/sljit usa una copia local.
#
# Configuración: arquitectura automática, sin depuración ni modo verboso, y
# memoria W^X (cada función en sus propias páginas, escritas con RW y luego
# pasadas a RX con mprotect; nunca RWX).
include(FetchContent)
FetchContent_Declare(sljit
    GIT_REPOSITORY https://github.com/zherczeg/sljit.git
    GIT_TAG eadd062ff2feacfdb9107e455409a4c0dc27acf7
)
FetchContent_GetProperties(sljit)
if(NOT sljit_POPULATED)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)   # FetchContent_Populate sin add_subdirectory
    endif()
    FetchContent_Populate(sljit)
endif()

add_library(kintsugi_sljit STATIC ${sljit_SOURCE_DIR}/sljit_src/sljitLir.c)
set_target_properties(kintsugi_sljit PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11)
target_include_directories(kintsugi_sljit SYSTEM PUBLIC ${sljit_SOURCE_DIR}/sljit_src)
target_compile_definitions(kintsugi_sljit PUBLIC
    SLJIT_CONFIG_AUTO=1
    SLJIT_DEBUG=0
    SLJIT_VERBOSE=0
    SLJIT_WX_EXECUTABLE_ALLOCATOR=1
)
target_compile_options(kintsugi_sljit PRIVATE -w)
