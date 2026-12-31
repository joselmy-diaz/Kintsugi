#ifndef MARKUP_CHECK_H
#define MARKUP_CHECK_H

// Comprobar las etiquetas de un programa sin ejecutarlo (kintsugictl check).
//
// Qué etiquetas y atributos hay no lo sabe el compilador: lo dice el plugin que
// da el marcado (KFN_PLUGIN_CHECK_MARKUP, kintsugi_plugin_api.h). Aquí se le pasa cada
// elemento con lo que está escrito tal cual; lo que sale de una expresión va
// marcado como desconocido. Sin esa función en el plugin no se comprueba nada.

#include <stdbool.h>
#include "DataCore.h"

/** Con true, las compilaciones siguientes comprueban también las etiquetas. */
void markup_check_enable(bool on);
bool markup_check_enabled(void);

/** Comprueba las de `tokens` (ya con los include y los import) y dice sus
 *  errores. El mismo error se dice una vez por proceso, aunque varios programas
 *  incluyan ese archivo. */
void markup_check(KValue tokens);

/** Los archivos con errores de la última comprobación (un arreglo de rutas). Prestado. */
KValue markup_check_files(void);

#endif
