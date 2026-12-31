// El cargador de plugins (plugin_autoload.h). Qué funciones da cada archivo lo
// lee plugin_symbols.c; aquí, cuáles valen, cuándo se abren y su registro en root.
#define _GNU_SOURCE
#include "plugin_autoload.h"

#include <dirent.h>
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "VMInstruction.h"
#include "logging.h"
#include "plugin_info.h"
#include "plugin_symbols.h"

// Al arrancar solo se leen los nombres de las funciones: uno que abre ventanas
// arrastra muchas bibliotecas, y abrirlo en cada script costaba ~37 ms.
typedef enum { PLUGIN_PENDING, PLUGIN_OPEN, PLUGIN_FAILED } PluginState;

typedef struct {
    char*           path;
    char*           name;        // el de la biblioteca
    PluginSymbols   symbols;
    PluginState     state;
    void*           handle;      // abierto
    PluginFunction* functions;   // abierto: una por símbolo
} Plugin;

// Todos, en el orden de las carpetas. No se quita ninguno, así que un índice y un
// puntero valen siempre. El candado se toma antes que root_lock.
static pthread_mutex_t plugins_lock = PTHREAD_MUTEX_INITIALIZER;
static Plugin** plugins;
static size_t   plugin_count;

// El plugin elegido para cada módulo (plugin_autoload_prefer).
typedef struct {
    char* module;
    char* path;   // realpath
    bool  seen;   // estaba en una de las carpetas
} Preference;
static Preference* preferences;
static size_t      preference_count;

// ============================================================================
// Registrar en root
// ============================================================================

// Un módulo que se está armando: copia del que hubiera en root más las
// funciones nuevas. Se publica entero al final (register_functions).
typedef struct {
    const char* name;
    KValue      dict;
} StagedModule;

static bool copy_entry(const char* key, KValue value, void* ud) {
    dc_dict_put(*(KValue*)ud, key, value);
    return true;
}

static KValue staged_module(StagedModule** staged, int* count, const char* name) {
    for (int i = 0; i < *count; i++)
        if (strcmp((*staged)[i].name, name) == 0) return (*staged)[i].dict;
    KValue existing = dc_dict_get(root, name);
    if (!kv_is_null(existing) && !dc_is_dict(existing)) {
        LOG_ERROR("Module %s exists but is not a dictionary", name);
        return KV_NULL;
    }
    StagedModule* grown = realloc(*staged, (size_t)(*count + 1) * sizeof **staged);
    if (!grown) return KV_NULL;
    *staged = grown;
    KValue dict = dc_tree_new();
    dc_make_immortal(dict);   // inmortal, como todo root
    if (!kv_is_null(existing)) dc_dict_foreach(existing, copy_entry, &dict);
    (*staged)[*count] = (StagedModule){ .name = name, .dict = dict };
    (*count)++;
    return dict;
}

/**
 * Registra en root las funciones de un plugin, todas con una sola toma del
 * candado de escritura. Cada módulo se arma aparte (copia del que hubiera) y
 * se publica entero al final: otro worker puede estar leyéndolo sin candado
 * (daemon.read en vm_path_step). Quien ya tenía el módulo anterior lo sigue
 * leyendo tal cual (es inmortal y nadie lo cambia). Las del módulo "main" van
 * directas a root (se lee con el candado).
 *
 * Todo se crea en un heap propio que dura lo que el proceso: el plugin puede
 * abrirlo un hilo que acaba antes (los de parallel), y su heap se va con él.
 */
static void register_functions(const Plugin* p) {
    StagedModule* staged = NULL;
    int nstaged = 0;
    static KHeap* plugins_heap = NULL;   // solo se usa con root_lock de escritura
    pthread_rwlock_wrlock(&root_lock);
    if (!plugins_heap) {
        // La primera vez es al arrancar, en el hilo que creó root: inmortal,
        // para que se pueda escribir desde otro heap (con el candado).
        dc_make_immortal(root);
        plugins_heap = dc_heap_create("plugins");
    }
    KHeap* before = dc_heap_enter(plugins_heap);
    for (size_t i = 0; i < p->symbols.count && !kv_is_null(root); i++) {
        const PluginFunction* f = &p->functions[i];
        KValue target = strcmp(f->module, "main") == 0 ? root : staged_module(&staged, &nstaged, f->module);
        if (kv_is_null(target)) continue;
        KValue function = newFunction(f->call);
        dc_make_immortal(function);
        dc_dict_put(target, f->name, function);
        dc_release(function);
    }
    for (int i = 0; i < nstaged; i++) {
        dc_dict_put(root, staged[i].name, staged[i].dict);
        dc_release(staged[i].dict);
    }
    dc_heap_enter(before);
    atomic_fetch_add_explicit(&root_version, 1, memory_order_release);
    pthread_rwlock_unlock(&root_lock);
    free(staged);
}

// ============================================================================
// Abrir
// ============================================================================

bool plugin_api_matches(void* handle, const char* path, char* why, size_t size) {
    int (*api)(void) = (int (*)(void))dlsym(handle, "kfn_plugin_api_version");
    if (api && api() == KINTSUGI_PLUGIN_API_VERSION) return true;
    if (!api) snprintf(why, size, "%s is not a plugin for Kintsugi: it has no KFN_PLUGIN_NAME", path);
    else snprintf(why, size, "%s was built for version %d of the plugin API and this Kintsugi needs version %d: "
                  "build it again with the SDK of this Kintsugi", path, api(), KINTSUGI_PLUGIN_API_VERSION);
    return false;
}

static void* function_symbol(const Plugin* p, const char* symbol, const char* suffix) {
    char name[256];
    int n = snprintf(name, sizeof name, "%s%s", symbol, suffix);
    return n > 0 && (size_t)n < sizeof name ? dlsym(p->handle, name) : NULL;
}

static bool open_library(Plugin* p) {
    char why[PATH_MAX + 256];
    p->handle = dlopen(p->path, RTLD_NOW | RTLD_LOCAL);
    if (!p->handle) {
        // Lo que falta puede ser algo que el SDK ya no da.
        LOG_ERROR("Could not open the plugin %s (if it was built for another Kintsugi, build it again): %s", p->path, dlerror());
        return false;
    }
    if (!plugin_api_matches(p->handle, p->path, why, sizeof why)) {
        LOG_ERROR("%s", why);
        return false;
    }
    p->functions = calloc(p->symbols.count, sizeof *p->functions);
    for (size_t i = 0; p->functions && i < p->symbols.count; i++) {
        const PluginSymbol* s = &p->symbols.list[i];
        p->functions[i] = (PluginFunction){
            .module = s->module,
            .name = s->function,
            .call = (Fun)dlsym(p->handle, s->symbol),
            .get_args = (Args* (*)(void))function_symbol(p, s->symbol, "_args"),
            .get_desc = (const char* (*)(void))function_symbol(p, s->symbol, "_desc"),
        };
    }
    return p->functions != NULL;
}

/** Abre el plugin si no se intentó ya (con plugins_lock). true si está abierto. */
static bool open_plugin(Plugin* p) {
    if (p->state != PLUGIN_PENDING) return p->state == PLUGIN_OPEN;
    if (!open_library(p)) {
        // Sin dlclose: lo que trae consigo (SDL, OpenMP...) no siempre se puede descargar, y
        // pierde la memoria que reservó al abrirse. Solo pasa una vez por plugin.
        p->state = PLUGIN_FAILED;
        return false;
    }
    register_functions(p);
    p->state = PLUGIN_OPEN;
    LOG_INFO("Plugin %s opened: %zu functions", p->name, p->symbols.count);
    return true;
}

// Abre los que dan el módulo. true si alguno lo está.
static bool open_module(const char* module) {
    bool any = false;
    for (size_t i = 0; i < plugin_count; i++)
        if (plugin_symbols_give(&plugins[i]->symbols, module) && open_plugin(plugins[i])) any = true;
    return any;
}

// ============================================================================
// Las carpetas
// ============================================================================

static void free_plugin(Plugin* p) {
    if (!p) return;
    plugin_symbols_free(&p->symbols);
    free(p->path);
    free(p->name);
    free(p);
}

// El plugin de un archivo, sin abrir, o NULL si no da ninguna función.
static Plugin* read_plugin(const char* path) {
    Plugin* p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->path = strdup(path);
    p->name = plugin_library_name(path);
    if (p->path && p->name && plugin_symbols_read(path, &p->symbols)) {
        if (p->symbols.count > 0) return p;
        LOG_WARN("%s is not a plugin: it gives no kfn_ function", path);
    }
    free_plugin(p);
    return NULL;
}

// Lo pone en la lista (se queda con p), y lo abre si da funciones globales.
static bool add_plugin(Plugin* p) {
    Plugin** longer = realloc(plugins, (plugin_count + 1) * sizeof *longer);
    if (!longer) {
        free_plugin(p);
        return false;
    }
    plugins = longer;
    plugins[plugin_count++] = p;
    return plugin_symbols_give(&p->symbols, "main") ? open_plugin(p) : true;
}

// La elección cuyo archivo es este, o NULL.
static Preference* preference_file(const char* path) {
    char resolved[PATH_MAX];
    if (preference_count == 0 || !realpath(path, resolved)) return NULL;
    for (size_t i = 0; i < preference_count; i++)
        if (strcmp(preferences[i].path, resolved) == 0) return &preferences[i];
    return NULL;
}

// ¿Se eligió otro archivo para uno de sus módulos?
static bool other_chosen(const Plugin* p, const Preference* own) {
    for (size_t i = 0; i < preference_count; i++) {
        if (own == &preferences[i] || !plugin_symbols_give(&p->symbols, preferences[i].module)) continue;
        LOG_INFO("Plugin %s skipped: '%s' comes from %s", p->path, preferences[i].module, preferences[i].path);
        return true;
    }
    return false;
}

// ¿Tienen todos sus módulos su propio lib<module>.so al lado? Entonces este es
// otra compilación (libhello-lite.so), que solo se usa si se elige.
static bool other_build(const Plugin* p) {
    const char* slash = strrchr(p->path, '/');
    for (size_t i = 0; i < p->symbols.count; i++) {
        const char* module = p->symbols.list[i].module;
        char usual[PATH_MAX];
        int n = snprintf(usual, sizeof usual, "%.*s/lib%s.so", slash ? (int)(slash - p->path) : 1, slash ? p->path : ".", module);
        if (strcmp(module, p->name) == 0 || strcmp(module, "main") == 0 || n < 0 || (size_t)n >= sizeof usual ||
            access(usual, R_OK) != 0) return false;
    }
    LOG_INFO("Plugin %s skipped: the one with the name of its module is next to it", p->path);
    return true;
}

static const char* file_name(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

// ¿Alguno de los `end` primeros (los de las carpetas anteriores) es ese archivo o
// da uno de sus módulos? Las funciones globales no cuentan: varios suman las suyas.
static bool given_before(const Plugin* p, size_t end) {
    for (size_t i = 0; i < end; i++) {
        bool same = strcmp(file_name(plugins[i]->path), file_name(p->path)) == 0;
        for (size_t k = 0; k < p->symbols.count && !same; k++) {
            const char* module = p->symbols.list[k].module;
            same = strcmp(module, "main") != 0 && plugin_symbols_give(&plugins[i]->symbols, module);
        }
        if (!same) continue;
        LOG_INFO("Plugin %s skipped: %s goes first", p->path, plugins[i]->path);
        return true;
    }
    return false;
}

// Los plugins de una carpeta (con plugins_lock): cuántos valen.
static int scan_directory(const char* folder) {
    DIR* dir = opendir(folder);
    if (!dir) {
        LOG_ERROR("Failed to open plugins directory: %s", folder);
        return 0;
    }
    int count = 0;
    size_t earlier = plugin_count;
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        // Solo "libX.so": libX.so.1 es la misma biblioteca.
        size_t length = strlen(entry->d_name);
        if (entry->d_name[0] == '.' || length <= 3 || strcmp(entry->d_name + length - 3, ".so") != 0) continue;
        char path[PATH_MAX];
        struct stat st;
        int n = snprintf(path, sizeof path, "%s/%s", folder, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        Plugin* p = read_plugin(path);
        if (!p) continue;
        Preference* own = preference_file(path);
        if (own) own->seen = true;
        if (other_chosen(p, own) || (!own && (other_build(p) || given_before(p, earlier)))) free_plugin(p);
        else count += add_plugin(p);
    }
    closedir(dir);
    LOG_INFO("%d plugins in %s", count, folder);
    return count;
}

// Los elegidos pueden estar fuera de las carpetas (una ruta propia).
static int load_preferred(void) {
    int count = 0;
    for (size_t i = 0; i < preference_count; i++) {
        if (preferences[i].seen || access(preferences[i].path, R_OK) != 0) continue;
        preferences[i].seen = true;
        Plugin* p = read_plugin(preferences[i].path);
        if (p && other_chosen(p, &preferences[i])) free_plugin(p);
        else if (p) count += add_plugin(p);
    }
    return count;
}

int plugin_load_directory(const char* dirpath) {
    pthread_mutex_lock(&plugins_lock);
    int count = (dirpath ? scan_directory(dirpath) : 0) + load_preferred();
    pthread_mutex_unlock(&plugins_lock);
    return count;
}

int plugin_load_all_directories(void) {
    int count = 0;
    pthread_mutex_lock(&plugins_lock);
    for (size_t i = 0; i < plugin_dir_count(); i++) count += scan_directory(plugin_dir(i));
    count += load_preferred();
    pthread_mutex_unlock(&plugins_lock);
    return count;
}

void plugin_autoload_prefer(const char* module, const char* path) {
    if (!module || !*module) return;
    size_t i = 0;
    while (i < preference_count && strcmp(preferences[i].module, module) != 0) i++;
    if (i < preference_count) {
        free(preferences[i].module);
        free(preferences[i].path);
        preferences[i] = preferences[--preference_count];
    }
    if (!path || !*path) return;
    Preference* grown = realloc(preferences, (preference_count + 1) * sizeof *grown);
    if (!grown) return;
    preferences = grown;
    char resolved[PATH_MAX];
    Preference p = { strdup(module), strdup(realpath(path, resolved) ? resolved : path), false };
    if (p.module && p.path) preferences[preference_count++] = p;
    else { free(p.module); free(p.path); }
}

// ============================================================================
// Usar y preguntar
// ============================================================================

// KINTSUGI_ONLY_PLUGINS="fs math": los únicos que se abren al usarlos, se
// importen o no (un módulo con carpetas: kintsugictl module).
static bool plugin_wanted(const char* name) {
    const char* only = getenv("KINTSUGI_ONLY_PLUGINS");
    size_t length = strlen(name);
    for (const char* p = only; p && *p;) {
        p += strspn(p, " ");
        size_t n = strcspn(p, " ");
        if (n == length && strncmp(p, name, n) == 0) return true;
        p += n;
    }
    return !only;
}

bool plugin_autoload_module(const char* name) {
    if (!name || !*name || !plugin_wanted(name)) return false;
    pthread_mutex_lock(&plugins_lock);
    bool open = open_module(name);
    pthread_mutex_unlock(&plugins_lock);
    return open;
}

bool plugin_autoload_offers(const char* module) {
    if (!module || !*module) return false;
    bool found = false;
    pthread_mutex_lock(&plugins_lock);
    for (size_t i = 0; i < plugin_count && !found; i++) found = plugin_symbols_give(&plugins[i]->symbols, module);
    pthread_mutex_unlock(&plugins_lock);
    return found;
}

void* plugin_autoload_symbol(const char* module, const char* symbol) {
    if (!module || !symbol) return NULL;
    plugin_autoload_module(module);
    void* found = NULL;
    pthread_mutex_lock(&plugins_lock);
    for (size_t i = 0; i < plugin_count && !found; i++) {
        const Plugin* p = plugins[i];
        if (p->state == PLUGIN_OPEN && plugin_symbols_give(&p->symbols, module)) found = dlsym(p->handle, symbol);
    }
    pthread_mutex_unlock(&plugins_lock);
    return found;
}

bool plugin_gives_module(const char* path, const char* module) {
    PluginSymbols symbols;
    bool gives = plugin_symbols_read(path, &symbols) && plugin_symbols_give(&symbols, module);
    plugin_symbols_free(&symbols);
    return gives;
}

void plugin_foreach(PluginVisitor visit, void* user_data) {
    if (!visit) return;
    pthread_mutex_lock(&plugins_lock);
    bool more = true;
    for (size_t i = 0; i < plugin_count; i++) open_plugin(plugins[i]);
    for (size_t i = 0; i < plugin_count && more; i++) {
        const Plugin* p = plugins[i];
        if (p->state != PLUGIN_OPEN) continue;
        PluginView view = { .name = p->name, .functions = p->functions, .function_count = p->symbols.count };
        more = visit(&view, user_data);
    }
    pthread_mutex_unlock(&plugins_lock);
}
