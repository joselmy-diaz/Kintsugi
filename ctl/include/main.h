#ifndef MAIN_H
#define MAIN_H

// Inclusiones estándar
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>

// Inclusiones del proyecto
#include "DataCore.h"

// KINTSUGI_VERSION: config.h (CMakeLists.txt raíz)
#include "config.h"

/** Shell interactiva; devuelve el código de salida (el de exit(code), o 0). */
int Shell(KValue thisApp);

#endif // MAIN_H