#ifndef CTL_CONFINE_H
#define CTL_CONFINE_H

#include "DataCore.h"
#include "kintsugi_calls.h"

/** Quien está entre el módulo y quien lo llama: una función del programa, que recibe
 *  ("call", línea), ("ask", lo que pide el módulo) o ("end", null) y da un texto. */
typedef struct { VM* vm; KValue function; const char* mark; } Between;

/**
 * Ejecuta `program` (un .kbc) en otro proceso que solo puede leer las carpetas de
 * `read`, y leer y cambiar las de `write` (arreglos de rutas), sin red y solo con
 * los plugins de `plugins` ("fs math"). `folder`: desde dónde son sus rutas
 * relativas. Le pasa las llamadas que llegan por la entrada (ctl/module.pz) hasta que se
 * acaba, y devuelve el código con que termina; 1, y lo dice, si no se pudo.
 * Con `plugins` NULL no se limita: puede lo mismo que quien lo ejecuta.
 */
int ctl_confined(const char* program, const char* folder, const char* plugins, KValue read, KValue write, const Between* between);

#endif // CTL_CONFINE_H
