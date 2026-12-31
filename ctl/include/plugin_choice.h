// Qué biblioteca da cada módulo en kintsugictl: la de siempre (lib<módulo>.so) o
// la que se elija, de más a menos prioridad, con:
//   --use MÓDULO=NOMBRE|RUTA                (solo esa ejecución; se puede repetir)
//   KINTSUGI_USE="MÓDULO=NOMBRE|RUTA:..."   (variable de entorno)
//   kintsugictl plugin use MÓDULO NOMBRE    (~/.config/kintsugi/plugins.conf)
// Un NOMBRE es libNOMBRE.so en una carpeta de plugins (KINTSUGI_PLUGIN_PATH y
// después PLUGINS_DIR, plugin_info.h); una RUTA lleva una barra. La orden
// `kintsugictl plugin` está en ctl/plugin.pz.
#ifndef PLUGIN_CHOICE_H
#define PLUGIN_CHOICE_H

#include "DataCore.h"

#include <stdbool.h>

/** Quita de argv los `--use VALOR` de antes de `--` y los apunta. Devuelve el
 *  argc que queda, o -1 si uno no vale (el error ya se dijo). */
int plugin_choice_flags(int argc, const char* argv[]);

/** Lee las demás y se las dice a la carga de plugins (plugin_autoload_prefer).
 *  false, con el error ya dicho, si una de --use o KINTSUGI_USE no está. */
bool plugin_choice_apply(void);

/** Los plugins de los descriptores y los elegidos:
 *  {config, plugins: [{module, name, file, used, by}]}. */
KValue plugin_choice_list(void);

/** Dónde está el plugin NOMBRE|RUTA y si da `module`: {file, version, description}
 *  o {error}. Lo abre: ejecuta su código. */
KValue plugin_choice_inspect(const char* module, const char* value);

#endif
