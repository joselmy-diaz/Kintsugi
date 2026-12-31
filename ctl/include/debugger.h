#ifndef DEBUGGER_H
#define DEBUGGER_H

#include <stdbool.h>
#include "VMInstruction.h"

/**
 * El depurador (kintsugictl debug --control CARPETA app.pz): puntos de parada, paso a paso y
 * valores, para el programa que lo pide por dos archivos de esa carpeta (docs/vm/DEBUG.md).
 *
 * debugger_open: antes de compilar. false (y dice por qué) si la carpeta no sirve.
 * debugger_attach: con la VM creada y sus líneas; espera a que le digan que empiece.
 * debugger_end: el programa terminó con ese código.
 * Sin debugger_open, las otras dos no hacen nada.
 */
bool debugger_open(const char* folder);
void debugger_attach(VM* vm);
void debugger_end(int code);

#endif
