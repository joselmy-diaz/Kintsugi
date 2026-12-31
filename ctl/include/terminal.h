#ifndef KINTSUGI_TERMINAL_H
#define KINTSUGI_TERMINAL_H

// Colores en la salida de la terminal (solo si es una terminal y no existe
// NO_COLOR).

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define T_RESET    "\x1b[0m"
#define T_NEGRITA  "\x1b[1m"
#define T_ROJO     "\x1b[31m"
#define T_VERDE    "\x1b[32m"
#define T_AMARILLO "\x1b[33m"
#define T_CIAN     "\x1b[36m"
#define T_GRIS     "\x1b[90m"

/** true si se usan colores en `f` (terminal y sin NO_COLOR). */
bool term_colores(FILE* f);
/** El código si hay colores en stdout, "" si no. */
const char* tc(const char* codigo);

#endif
