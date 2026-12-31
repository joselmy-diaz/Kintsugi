# Versión mínima de CMake
cmake_minimum_required(VERSION 3.10)
# Nombre del proyecto
project(Interpreter)

# Habilitar optimización en modo Release
set(CMAKE_C_FLAGS_RELEASE "-O2")


# Usa el programa lemon
find_program(LEMON_EXECUTABLE lemon)
if(NOT LEMON_EXECUTABLE)
    message(FATAL_ERROR "No se encontró el ejecutable 'lemon'. Instálalo con: sudo apt install lemon")
endif()

# Agrega una regla personalizada para generar el parser

# Function to generate parser with Lemon
function(add_lemon_parser TARGET_NAME INPUT_FILE )
    set(LEMON_INPUT ${CMAKE_CURRENT_SOURCE_DIR}/${INPUT_FILE})
    get_filename_component(BASE_NAME ${INPUT_FILE} NAME_WE)
    set(OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
    set(LEMON_PP_INPUT  ${OUTPUT_DIR}/${BASE_NAME}.y)
    set(LEMON_OUTPUT    ${OUTPUT_DIR}/${BASE_NAME}.c)
    set(LEMON_HEADER    ${OUTPUT_DIR}/${BASE_NAME}.h)

    # Create output directory for generated files
    file(MAKE_DIRECTORY ${OUTPUT_DIR})
    
    # Convertir archivos adicionales a rutas absolutas
    set(ADDITIONAL_FILES "")
    foreach(file ${ARGN})
        list(APPEND ADDITIONAL_FILES ${CMAKE_CURRENT_SOURCE_DIR}/${file})
    endforeach()

    add_custom_command(
        OUTPUT ${LEMON_OUTPUT} ${LEMON_HEADER}
        COMMAND cat ${CMAKE_CURRENT_SOURCE_DIR}/src/parsers/tokens.yinc ${LEMON_INPUT} ${ADDITIONAL_FILES} > ${LEMON_PP_INPUT}
        COMMAND ${LEMON_EXECUTABLE} -p -d${OUTPUT_DIR} ${LEMON_PP_INPUT}
        DEPENDS ${LEMON_INPUT} ${CMAKE_CURRENT_SOURCE_DIR}/src/parsers/tokens.yinc ${ADDITIONAL_FILES}
        COMMENT "Generando parser ${BASE_NAME} con Lemon (tokens.yinc + ${INPUT_FILE})..."
        VERBATIM
    )
    
    # Create a custom target for this parser
    add_custom_target(${TARGET_NAME} DEPENDS ${LEMON_OUTPUT} ${LEMON_HEADER})
    
    # Set variables in parent scope with unique names
    set(${TARGET_NAME}_OUTPUT ${LEMON_OUTPUT} PARENT_SCOPE)
    set(${TARGET_NAME}_HEADER ${LEMON_HEADER} PARENT_SCOPE)
    set(${TARGET_NAME}_HEADER_DIR ${OUTPUT_DIR} PARENT_SCOPE)
endfunction()

# Use the function
add_lemon_parser(parser_piece
    src/parsers/piece.y
    src/parsers/markup.yinc
)


# La biblioteca de Kintsugi (lib/*.pz, !# import "time") dentro del binario.
set(KINTSUGI_LIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../lib)
file(GLOB_RECURSE KINTSUGI_LIB_FILES CONFIGURE_DEPENDS ${KINTSUGI_LIB_DIR}/*.pz)
set(KINTSUGI_LIB_C ${CMAKE_CURRENT_BINARY_DIR}/generated/kintsugi_lib.c)
add_custom_command(
    OUTPUT ${KINTSUGI_LIB_C}
    COMMAND ${CMAKE_COMMAND} -DLIB_DIR=${KINTSUGI_LIB_DIR} -DOUT=${KINTSUGI_LIB_C}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake_embed_lib.cmake
    DEPENDS ${KINTSUGI_LIB_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/cmake_embed_lib.cmake
    COMMENT "Metiendo lib/*.pz (biblioteca de Kintsugi) en el intérprete"
    VERBATIM
)

# Archivos fuente del Interpreter
set(INTERPRETER_SOURCE 
    ${KINTSUGI_LIB_C}
    ${parser_piece_OUTPUT}
    src/TokenClassifier.c
    src/ScanText.c
    src/Scanner.c
    src/MarkupScanner.c
    src/MarkupCheck.c
    src/Preprocessor.c
    src/Sugar.c
    src/modules/info.c
    src/modules/tokens.c
    src/modules/files.c
    src/modules/directives.c
    src/modules/connect.c
    src/modules/names.c
    src/modules/import.c
    src/modules/plugins.c
    src/modules/project.c
    src/modules/expand.c
    src/compiler/compiler.c
    src/compiler/prescan.c
    src/compiler/props.c
    src/compiler/names.c
    src/compiler/locals.c
    src/compiler/functions.c
    src/compiler/values.c
    src/compiler/calls.c
    src/compiler/loops.c
    src/compiler/link.c
    src/compiler/markup.c
    src/compiler/syntax.c
)

# Crear la biblioteca
add_library(${PROJECT_NAME} STATIC ${INTERPRETER_SOURCE})
# Lo que escribe Lemon deja parámetros y variables sin usar.
set_source_files_properties(${parser_piece_OUTPUT} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter;-Wno-unused-variable")
# Make sure the parser is built before the executable
add_dependencies(${PROJECT_NAME} parser_piece)
# Agregar librería de Flex/Bison
target_include_directories(${PROJECT_NAME} PUBLIC
    ./include
    ${parser_piece_HEADER_DIR}
    ${CMAKE_SOURCE_DIR}/kit/vm/include
)

target_include_directories(${PROJECT_NAME} PRIVATE src/compiler)

target_link_libraries(${PROJECT_NAME} PUBLIC DataCore)

