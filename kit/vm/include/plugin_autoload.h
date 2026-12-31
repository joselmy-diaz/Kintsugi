/**
 * @file plugin_autoload.h
 * @brief El cargador de plugins de la VM: de qué carpetas salen, cuándo se
 *        abren y cómo llegan sus funciones a los scripts.
 *
 * Es de la VM y de sus clientes; no va en el SDK. Lo que escribe un plugin está
 * en kintsugi_plugin_api.h. Explicación: docs/vm/PLUGIN_AUTOLOAD_GUIDE.md.
 */
#ifndef PLUGIN_AUTOLOAD_H
#define PLUGIN_AUTOLOAD_H

#include <stdbool.h>
#include <stddef.h>
#include "DataCore.h"
#include "kintsugi_plugin_api.h"

// ============================================================================
// Cargar
// ============================================================================

/**
 * Los plugins de un directorio. Solo se leen los nombres de sus funciones
 * (plugin_symbols.h): cada uno se abre la primera vez que un script usa uno de
 * sus módulos. Los que dan funciones globales (módulo "main") se abren ya, porque
 * por el nombre no se sabe que son de un plugin.
 *
 * @return Cuántos plugins hay para usar
 */
int plugin_load_directory(const char* dirpath);

/**
 * Lo mismo con todas las carpetas de plugins (plugin_info.h): las de
 * KINTSUGI_PLUGIN_PATH y después PLUGINS_DIR. Un plugin de una carpeta se
 * salta si otra anterior tiene ese archivo o da uno de sus módulos. El
 * demonio no la usa: carga solo PLUGINS_DIR.
 */
int plugin_load_all_directories(void);

/**
 * El módulo `module` sale solo del plugin `path` (puede estar fuera de las
 * carpetas de plugins): los otros archivos que lo dan no se cargan. Uno por
 * módulo; con `path` NULL se quita. Llamarla antes de cargar las carpetas.
 * Sin elegir, si varios de una carpeta dan un módulo vale lib<module>.so.
 */
void plugin_autoload_prefer(const char* module, const char* path);

// ============================================================================
// Usar
// ============================================================================

/** true si alguno de los plugins cargados, abierto o no, da el módulo. */
bool plugin_autoload_offers(const char* module);

/**
 * Abre los plugins que dan el módulo `name`, si no lo están. Lo llama LOAD_VAR
 * cuando un nombre no está en ningún ámbito; no debe llamarse con root_lock
 * tomado. true si hay que volver a buscar: el módulo ya está en root. Cada
 * plugin se intenta abrir una sola vez.
 */
bool plugin_autoload_module(const char* name);

// plugin_autoload_symbol: es del SDK (kintsugi_plugin_api.h).

// ============================================================================
// Preguntar
// ============================================================================

/** true si el archivo `path` da el módulo `module`. Lee sus símbolos, sin abrirlo. */
bool plugin_gives_module(const char* path, const char* module);

/** ¿Está compilado (dlopen) con la versión del SDK de esta VM? Si no, en `why`
 *  qué pasa y qué hacer. */
bool plugin_api_matches(void* handle, const char* path, char* why, size_t size);

typedef struct {
    const char* module;             // "main": es global
    const char* name;
    Fun         call;
    Args*       (*get_args)(void);  // NULL si no lo dice
    const char* (*get_desc)(void);  // NULL si no lo dice
} PluginFunction;

typedef struct {
    const char*           name;     // el de la biblioteca, sin "lib" ni ".so"
    const PluginFunction* functions;
    size_t                function_count;
} PluginView;

/** Recorre los plugins, abriendo los que falten; si visit devuelve false, para. */
typedef bool (*PluginVisitor)(const PluginView* plugin, void* user_data);
void plugin_foreach(PluginVisitor visit, void* user_data);

#endif // PLUGIN_AUTOLOAD_H
