# Genera un .c con lo que va dentro de kintsugictl: la plantilla de init
# (CLI_DIR, ctl/template/, con PREFIX delante del nombre: "template/main.pz") y
# ctl.pz ya compilado (ctl.kbc y ctl.kbc.map, de EXTRA_DIR: los compila
# kintsugi-compile).
#   cmake -DCLI_DIR=ctl/template -DPREFIX=template/ -DEXTRA_DIR=dir -DOUT=ctl_files.c -P ctl/embed_cli.cmake
file(GLOB_RECURSE found RELATIVE ${CLI_DIR} LIST_DIRECTORIES false ${CLI_DIR}/*)
list(SORT found)
set(files "")
set(paths "")
foreach(file ${found})
    list(APPEND files "${PREFIX}${file}")
    list(APPEND paths "${CLI_DIR}/${file}")
endforeach()
# La plantilla de init --plugin (ctl/template_plugin/): "plugin/README.md".
if(PLUGIN_DIR)
    file(GLOB_RECURSE found RELATIVE ${PLUGIN_DIR} LIST_DIRECTORIES false ${PLUGIN_DIR}/*)
    list(SORT found)
    foreach(file ${found})
        list(APPEND files "plugin/${file}")
        list(APPEND paths "${PLUGIN_DIR}/${file}")
    endforeach()
endif()
if(EXTRA_DIR)
    file(GLOB extra RELATIVE ${EXTRA_DIR} LIST_DIRECTORIES false ${EXTRA_DIR}/*)
    foreach(file ${extra})
        list(APPEND files ${file})
        list(APPEND paths "${EXTRA_DIR}/${file}")
    endforeach()
endif()
set(arrays "")
set(entries "")
list(LENGTH files count)
set(i 0)
while(i LESS count)
    list(GET files ${i} file)
    list(GET paths ${i} path)
    file(READ ${path} hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," hex "${hex}")
    string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n    " hex "${hex}")
    file(SIZE ${path} size)
    string(APPEND arrays "static const char file_${i}[] = {\n    ${hex}0 };\n")
    string(APPEND entries "    { \"${file}\", file_${i}, ${size} },\n")
    math(EXPR i "${i} + 1")
endwhile()
file(WRITE ${OUT}.tmp "// Generado por ctl/embed_cli.cmake desde ctl/ (ctl.pz, compilado): no editar.
#include \"ctl_files.h\"

${arrays}
const CtlFile ctl_files[] = {
${entries}};
const size_t ctl_file_count = ${i};
")
# Solo se reescribe si cambió (no recompila todo en cada build).
file(COPY_FILE ${OUT}.tmp ${OUT} ONLY_IF_DIFFERENT)
file(REMOVE ${OUT}.tmp)
