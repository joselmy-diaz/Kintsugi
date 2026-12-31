// Los archivos de ctl/ dentro de kintsugictl (ctl/embed_cli.cmake):
// ctl.pz, el programa del cliente, y template/, la plantilla de `kintsugictl init`.
#ifndef CTL_FILES_H
#define CTL_FILES_H

#include <stddef.h>

typedef struct {
    const char* name;     // ruta dentro de ctl/: "ctl.pz", "template/main.pz"
    const char* text;     // termina en '\0'
    size_t      length;
} CtlFile;

extern const CtlFile ctl_files[];
extern const size_t ctl_file_count;

#endif
