#ifndef KINTSUGI_LIB_H
#define KINTSUGI_LIB_H

// La biblioteca estándar en .pz (lib/ en la raíz): sus módulos van dentro del
// binario y se importan con  !# import "time" in clock.
// KINTSUGI_LIB=/ruta hace que se lean de esa carpeta (para trabajar en ellos
// sin recompilar). Ver docs/implementation/menos-codigo.md (fase 2.1).

#include <stddef.h>

typedef struct {
    const char* name;   // "time", "ctl/init"... (ruta en lib/ sin .pz)
    const char* text;
    size_t      length;
} KintsugiLibFile;

extern const KintsugiLibFile kintsugi_lib_files[];
extern const size_t kintsugi_lib_count;

#endif
