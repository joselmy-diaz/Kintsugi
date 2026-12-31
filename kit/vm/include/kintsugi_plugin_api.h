/**
 * @file kintsugi_plugin_api.h
 * @brief Lo que escribe un plugin: sus funciones (KFN_*) y los argumentos que
 *        reciben. Se incluye con kintsugi_sdk.h; la guía es docs/vm/SDK.md.
 *
 * Una función de plugin recibe:
 *   - ctx:  la VM que la llama (kctx_*).
 *   - args: array con los argumentos, prestado (no hacer release).
 *   - self: el contexto global de la VM, prestado; si se llama un objeto
 *     llamable ({__call: función, ...}), el propio objeto.
 * y devuelve una referencia nueva (o KV_NULL). Los valores vienen del heap de
 * la VM que llama y lo que se devuelve se crea en ese mismo heap. Un plugin que
 * guarda valores entre llamadas o los pasa a otro hilo los guarda con
 * dc_share() o los manda por un canal.
 *
 *   KFN_ARGS(mod_hello) {
 *       Args* a = argsNew(1);
 *       argAdd(a, "name", ARG_STR, dc_string_new("world"));   // por defecto; Args se queda la referencia
 *       return a;
 *   }
 *   KFN_DESC(mod_hello) { return "Says hello"; }
 *   KFN_FUN(mod_hello) {                                      // mod.hello(name)
 *       Args* a = kfn_mod_hello_args();
 *       if (!argsParse(a, args)) { LOG_ERROR("mod.hello: %s", a->err); argsFree(a); return KV_NULL; }
 *       const char* name = dc_string_chars(argNamed(a, "name"));   // prestado
 *       ...
 *       argsFree(a);
 *       return dc_string_new("done");                              // referencia nueva
 *   }
 */
#ifndef KINTSUGI_PLUGIN_API_H
#define KINTSUGI_PLUGIN_API_H

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "DataCore.h"
#include "vm_log.h"   // LOG_ERROR y LOG_WARN con el sitio del programa
#include "utils/string_utils.h"

/**
 * La versión de lo que hay en el SDK. La VM solo abre los plugins de la suya:
 * lo que se quita o cambia de forma la sube; lo que se añade, no.
 */
#define KINTSUGI_PLUGIN_API_VERSION 3

struct VM;

/** Contexto de la llamada. Lo crea la VM en cada OP_CALL. */
typedef struct KContext {
    struct VM* vm;        // VM que llama
    KValue     globals;   // contexto global de la VM (prestado)
} KContext;

static inline struct VM* kctx_vm(const KContext* ctx)      { return ctx ? ctx->vm : NULL; }
static inline KValue     kctx_globals(const KContext* ctx) { return ctx ? ctx->globals : KV_NULL; }

/** Firma de una función de plugin. Igual que DcFun de DataCore. */
typedef DcFun Fun;

// ============================================================================
// Declarar las funciones y el plugin
// ============================================================================
//
//   kfn_<modulo>_<funcion>  -> <modulo>.<funcion>
//   kfn_<funcion>           -> <nombre de la biblioteca>.<funcion>
//
// La VM las encuentra por el nombre de sus símbolos: no hay que registrarlas.

#define KFN_EXPORT __attribute__((visibility("default")))

/** La función: KValue kfn_name(KContext* ctx, KValue args, KValue self). */
#define KFN_FUN(name) \
    KFN_EXPORT KValue kfn_##name (KContext* ctx, KValue args, KValue self)

/** Sus argumentos (un Args* nuevo), para vm.functions y para argsParse. Opcional. */
#define KFN_ARGS(name) \
    KFN_EXPORT Args* kfn_##name##_args(void)

/** Qué hace, en una frase (en inglés). Opcional. */
#define KFN_DESC(name) \
    KFN_EXPORT const char* kfn_##name##_desc(void)

/** El nombre del plugin y la versión del SDK con que se compila. Obligatorio, una vez. */
#define KFN_PLUGIN_NAME(name) \
    KFN_EXPORT const char* kfn_plugin_name(void) { return name; } \
    KFN_EXPORT int kfn_plugin_api_version(void) { return KINTSUGI_PLUGIN_API_VERSION; }

#define KFN_PLUGIN_VERSION(ver) \
    KFN_EXPORT const char* kfn_plugin_version(void) { return ver; }

#define KFN_PLUGIN_DESC(desc) \
    KFN_EXPORT const char* kfn_plugin_description(void) { return desc; }

/**
 * Un plugin que abre archivos (`opens .page` en su descriptor):
 *
 *   KFN_PLUGIN_OPEN(path, options) { ...; return 0; }
 *
 * Lo llama kintsugictl con la ruta real, en el hilo principal y sin ningún
 * programa en marcha. `options` es un objeto con lo que se pidió en la línea de
 * órdenes; las que no se dieron no están o son null: theme y capture (textos),
 * width, height, frames y max_fps (números), check y screen (true o false).
 * Devuelve el código de salida; si no es 0, ya dijo por qué en stderr.
 */
typedef int (*KPluginOpen)(const char* path, KValue options);
#define KFN_PLUGIN_OPEN_SYMBOL "kfn_plugin_open"
#define KFN_PLUGIN_OPEN(path, options) \
    KFN_EXPORT int kfn_plugin_open(const char* path, KValue options)

/**
 * Un plugin que da las etiquetas de los scripts (`markup yes`) puede comprobarlas
 * sin ejecutar el programa (kintsugictl check):
 *
 *   KFN_PLUGIN_CHECK_MARKUP(element, report, data) { ...; report(data, element, "why"); }
 *
 * `element` es {tag, attributes, children}. Cada atributo es {name, value} si está
 * escrito tal cual, {name, unknown: true} si sale de una expresión, o {spread:
 * true} donde hay un {...objeto}. `children` son elementos iguales y textos; lo que
 * sale de una expresión o de un componente no está. Se llama con cada elemento
 * del que no se sabe quién lo contiene. `report` dice un error de `element` o de
 * uno de dentro; kintsugictl pone el archivo y la línea.
 */
typedef void (*KPluginMarkupReport)(void* data, KValue element, const char* message);
typedef void (*KPluginCheckMarkup)(KValue element, KPluginMarkupReport report, void* data);
#define KFN_PLUGIN_CHECK_MARKUP_SYMBOL "kfn_plugin_check_markup"
#define KFN_PLUGIN_CHECK_MARKUP(element, report, data) \
    KFN_EXPORT void kfn_plugin_check_markup(KValue element, KPluginMarkupReport report, void* data)

/**
 * Un símbolo del plugin que da `module` (lo abre si hace falta), o NULL. Con
 * esto un plugin usa las llamadas en C de otro sin enlazarlo.
 */
void* plugin_autoload_symbol(const char* module, const char* symbol);

// ============================================================================
// Leer lo que llega y preparar lo que se devuelve
// ============================================================================

/** El argumento i de una función de plugin (prestado), o null si no lo hay. */
static inline KValue kfn_arg(KValue args, uint32_t i) {
    return dc_is_array(args) && i < dc_array_len(args) ? dc_array_get(args, i) : KV_NULL;
}

/** El texto del argumento i (prestado), o NULL si no es un string. */
static inline const char* kfn_text(KValue args, uint32_t i) {
    KValue v = kfn_arg(args, i);
    return dc_is_string(v) ? dc_string_chars(v) : NULL;
}

/** options[name] (prestado), o null si no está o si `options` no es un objeto. */
static inline KValue kfn_option(KValue options, const char* name) {
    return dc_is_dict(options) ? dc_dict_get(options, name) : KV_NULL;
}

/** options[name] como texto (prestado), o NULL si no es un string. */
static inline const char* kfn_option_text(KValue options, const char* name) {
    KValue v = kfn_option(options, name);
    return dc_is_string(v) ? dc_string_chars(v) : NULL;
}

/** object[key] = value, y suelta la referencia de `value` (un valor recién creado). */
static inline void kfn_put(KValue object, const char* key, KValue value) {
    dc_dict_put(object, key, value);
    dc_release(value);
}

/**
 * Para las funciones que un script instalado en el demonio no puede usar,
 * porque sus permisos no las cubren (archivos, procesos, red, ventanas). Allí
 * da false y lo dice; `function` es el nombre entero, "fs.read".
 */
bool kfn_outside_daemon(const KContext* ctx, const char* function);

/** Objeto función (TYPE_FUNCTION). Referencia nueva. */
KValue newFunction(Fun func);

// ============================================================================
// Args: argumentos con nombre, tipo y valor por defecto
// ============================================================================

typedef enum : uint8_t {
    ARG_ANY,        // Cualquier tipo
    ARG_NUM,        // Número
    ARG_STR,        // String
    ARG_BOOL,       // Booleano
    ARG_ARR,        // Array
    ARG_REST        // Un array con todos (argRest), también los de los otros parámetros
} ArgType;

typedef struct {
    const char* name;
    KValue      value;    // valor actual/default
    KValue      owned;    // referencia que Args suelta en argsFree (default o REST)
    ArgType     type;
    bool        required;
} ArgSpec;

typedef struct {
    ArgSpec* spec;
    uint8_t  count;       // cantidad de specs
    uint8_t  cap;         // capacidad pedida en argsNew
    uint8_t  restIdx;     // índice REST (255 = ninguno)
    bool     ok;
    char     err[128];
} Args;

/** Args con capacidad para 'count' argumentos. */
Args* argsNew(int count);

/** Añade uno. Requerido si def es KV_NULL y el tipo no es REST.
 *  Args se queda la referencia de def (se suelta en argsFree). */
void argAdd(Args* a, const char* name, ArgType type, KValue def);

/** Lee un array de argumentos, un valor suelto o KV_NULL. false: a->err dice por qué. */
bool argsParse(Args* a, KValue args);

/** Valores prestados mientras vivan Args y los argumentos. */
KValue argNamed(Args* a, const char* name);
KValue argRest(Args* a);

void argsFree(Args* a);

#endif // KINTSUGI_PLUGIN_API_H
