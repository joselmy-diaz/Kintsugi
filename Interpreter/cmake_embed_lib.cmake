# Genera un .c con los módulos de lib/ (la biblioteca de Kintsugi: !# import "time") dentro.
#   cmake -DLIB_DIR=lib -DOUT=kintsugi_lib.c -P cmake_embed_lib.cmake
# Cada lib/x/y.pz se llama "x/y" (import "x/y").
file(GLOB_RECURSE files RELATIVE ${LIB_DIR} ${LIB_DIR}/*.pz)
list(SORT files)
set(arrays "")
set(entries "")
set(i 0)
foreach(file ${files})
    file(READ ${LIB_DIR}/${file} hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
    string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n    " hex "${hex}")
    file(SIZE ${LIB_DIR}/${file} size)
    string(REGEX REPLACE "\\.pz$" "" name "${file}")
    string(APPEND arrays "static const char file_${i}[] = {\n    ${hex}0 };\n")
    string(APPEND entries "    { \"${name}\", file_${i}, ${size} },\n")
    math(EXPR i "${i} + 1")
endforeach()
file(WRITE ${OUT}.tmp "// Generado por Interpreter/cmake_embed_lib.cmake desde lib/: no editar.
#include \"kintsugi_lib.h\"

${arrays}
const KintsugiLibFile kintsugi_lib_files[] = {
${entries}};
const size_t kintsugi_lib_count = ${i};
")
# Solo se reescribe si cambió (no recompila todo en cada build).
file(COPY_FILE ${OUT}.tmp ${OUT} ONLY_IF_DIFFERENT)
file(REMOVE ${OUT}.tmp)
