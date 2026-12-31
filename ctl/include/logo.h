// El logo de Kintsugi en texto (docs/img/logo.txt), con la versión en la
// costura de oro. Lo muestran --help y la shell.
#ifndef KINTSUGI_LOGO_H
#define KINTSUGI_LOGO_H

#include <stdio.h>

/** Escribe el logo en `f`, dorado si `f` es una terminal (y no hay NO_COLOR). */
void kintsugi_logo(FILE* f);

#endif
