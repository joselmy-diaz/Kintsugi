/**
 * @file plugin_symbols.h
 * @brief Las funciones que da un plugin, leídas de su archivo sin abrirlo.
 *
 * De la VM (plugin_autoload.c); no va en el SDK. Los nombres:
 *   kfn_<modulo>_<funcion>  -> <modulo>.<funcion>
 *   kfn_<funcion>           -> <nombre de la biblioteca>.<funcion>
 * kfn_x_args y kfn_x_desc son la firma y la descripción de kfn_x, y kfn_plugin_*
 * los datos del plugin: no son funciones.
 */
#ifndef PLUGIN_SYMBOLS_H
#define PLUGIN_SYMBOLS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char*       symbol;      // "kfn_math_floor"
    char*       module;      // "math"; "main" si es una función global
    const char* function;    // "floor" (dentro de symbol)
} PluginSymbol;

typedef struct {
    PluginSymbol* list;
    size_t        count;
} PluginSymbols;

/** El nombre de la biblioteca: "/ruta/libmath.so" -> "math" (con malloc; NULL sin memoria). */
char* plugin_library_name(const char* path);

/** Las funciones del archivo. false (y lo dice) si no se puede leer. Hay que
 *  llamar a plugin_symbols_free también si falla. */
bool plugin_symbols_read(const char* path, PluginSymbols* out);
void plugin_symbols_free(PluginSymbols* symbols);

/** ¿Alguna es del módulo? */
bool plugin_symbols_give(const PluginSymbols* symbols, const char* module);

#endif // PLUGIN_SYMBOLS_H
