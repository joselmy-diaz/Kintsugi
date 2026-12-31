#ifndef MAIN_WAITER_FILE_H
#define MAIN_WAITER_FILE_H

#include "DataCore.h"

struct VM;

/** open_file(path): lee el archivo sin bloquear la VM. Devuelve el waiter
 *  (referencia nueva); su resultado es el contenido, o null si no se pudo leer. */
KValue main_open_file_start(struct VM* vm, const char* path);

#endif // MAIN_WAITER_FILE_H
