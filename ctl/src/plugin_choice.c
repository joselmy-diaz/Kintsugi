// Elegir qué biblioteca da un módulo (ver plugin_choice.h).
#include "plugin_choice.h"

#include "kintsugi_plugin_api.h"
#include "plugin_autoload.h"
#include "plugin_info.h"

#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_CHOICES 32

typedef struct {
    char        module[PLUGIN_NAME_SIZE];
    char        file[PATH_MAX];
    const char* by;
} Choice;

static Choice choices[MAX_CHOICES];
static size_t choice_count;

static const char BY_FLAG[] = "--use", BY_ENV[] = "KINTSUGI_USE", BY_CONFIG[] = "plugins.conf";

static const Choice* choice_of(const char* module) {
    for (size_t i = 0; i < choice_count; i++)
        if (strcmp(choices[i].module, module) == 0) return &choices[i];
    return NULL;
}

static bool is_file(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// NOMBRE → libNOMBRE.so en la primera carpeta que lo tiene (o donde estaría);
// RUTA → absoluta, si existe. false si no es ni un nombre ni una ruta.
static bool library_path(const char* value, char out[PATH_MAX]) {
    if (!strchr(value, '/')) return plugin_find_library(value, out, PATH_MAX) || out[0];
    return realpath(value, out) || snprintf(out, PATH_MAX, "%s", value) < PATH_MAX;
}

// `text` ("módulo=valor", con `length` letras). La primera de un módulo gana.
static bool add_choice(const char* text, size_t length, const char* by) {
    char one[PATH_MAX + PLUGIN_NAME_SIZE];
    Choice c = { .by = by };
    if (length < sizeof one) {
        memcpy(one, text, length);
        one[length] = '\0';
        char* value = strchr(one, '=');
        if (value) *value++ = '\0';
        if (value && plugin_name_valid(one) && library_path(value, c.file)) {
            if (choice_of(one)) return true;
            if (choice_count == MAX_CHOICES) return false;
            snprintf(c.module, sizeof c.module, "%s", one);
            choices[choice_count++] = c;
            return true;
        }
    }
    fprintf(stderr, "❌ %s: \"%.*s\" is not MODULE=NAME or MODULE=PATH\n", by, (int)length, text);
    return false;
}

int plugin_choice_flags(int argc, const char* argv[]) {
    int out = 1;
    bool script_args = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) script_args = true;
        if (!script_args && strcmp(argv[i], "--use") == 0) {
            const char* value = i + 1 < argc ? argv[++i] : "";
            if (!add_choice(value, strlen(value), BY_FLAG)) return -1;
            continue;
        }
        argv[out++] = argv[i];
    }
    argv[out] = NULL;
    return out;
}

// ~/.config/kintsugi/plugins.conf (o en $XDG_CONFIG_HOME); "" sin HOME.
static void config_path(char out[PATH_MAX]) {
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    int n = -1;
    if (xdg && *xdg) n = snprintf(out, PATH_MAX, "%s/kintsugi/plugins.conf", xdg);
    else if (home && *home) n = snprintf(out, PATH_MAX, "%s/.config/kintsugi/plugins.conf", home);
    if (n < 0 || n >= PATH_MAX) out[0] = '\0';
}

// Una elección guardada cuya biblioteca ya no está no impide usar lo demás.
static void read_config(void) {
    char path[PATH_MAX], line[PATH_MAX + PLUGIN_NAME_SIZE];
    config_path(path);
    FILE* f = path[0] ? fopen(path, "r") : NULL;
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        size_t n = strcspn(line, "\r\n");
        if (n == 0 || line[0] == '#') continue;
        size_t before = choice_count;
        if (!add_choice(line, n, BY_CONFIG) || choice_count == before) continue;
        const Choice* c = &choices[before];
        if (is_file(c->file)) continue;
        fprintf(stderr, "⚠️  %s does not exist: using the usual %s (kintsugictl plugin reset %s)\n",
                c->file, c->module, c->module);
        choice_count = before;
    }
    fclose(f);
}

bool plugin_choice_apply(void) {
    const char* list = getenv(BY_ENV);
    while (list && *list) {
        size_t n = strcspn(list, ":");
        if (n > 0 && !add_choice(list, n, BY_ENV)) return false;
        list += n + (list[n] == ':');
    }
    for (size_t i = 0; i < choice_count; i++) {
        if (is_file(choices[i].file)) continue;
        fprintf(stderr, "❌ %s: %s does not exist\n", choices[i].by, choices[i].file);
        return false;
    }
    read_config();
    for (size_t i = 0; i < choice_count; i++) plugin_autoload_prefer(choices[i].module, choices[i].file);
    return true;
}

static void put_text(KValue object, const char* key, const char* text) {
    KValue v = dc_string_new(text ? text : "");
    dc_dict_put(object, key, v);
    dc_release(v);
}

static void push_plugin(KValue list, const char* module, const char* name, const char* file, bool used, const char* by) {
    KValue p = dc_tree_new();
    put_text(p, "module", module);
    put_text(p, "name", name);
    put_text(p, "file", file);
    dc_dict_put(p, "used", kv_bool(used));
    put_text(p, "by", by);
    dc_array_push(list, p);
    dc_release(p);
}

KValue plugin_choice_list(void) {
    KValue result = dc_tree_new(), list = dc_array_new(8);
    char path[PATH_MAX];
    config_path(path);
    put_text(result, "config", path);
    bool listed[MAX_CHOICES] = { false };
    for (size_t i = 0; i < plugin_info_count(); i++) {
        const PluginInfo* info = plugin_info(i);
        const char* slash = strrchr(info->file, '/');
        snprintf(path, sizeof path, "%.*s/lib%s.so", (int)(slash - info->file), info->file, info->name);
        if (!is_file(path)) continue;   // solo el descriptor: no hay nada que abrir
        char real[PATH_MAX], usual[PATH_MAX];
        const Choice* c = choice_of(info->module);
        bool chosen = c && realpath(path, real) && strcmp(real, c->file) == 0;
        if (chosen) listed[c - choices] = true;
        bool used = c ? chosen : plugin_find_library(info->module, usual, sizeof usual) ? strcmp(usual, path) == 0 : !info->shadowed;
        push_plugin(list, info->module, info->name, path, used, chosen ? c->by : used ? "default" : "");
    }
    for (size_t i = 0; i < choice_count; i++)   // rutas de fuera de las carpetas
        if (!listed[i]) push_plugin(list, choices[i].module, choices[i].file, choices[i].file, true, choices[i].by);
    dc_dict_put(result, "plugins", list);
    dc_release(list);
    return result;
}

static const char* plugin_text(void* handle, const char* symbol) {
    const char* (*get)(void) = (const char* (*)(void))dlsym(handle, symbol);
    return get ? get() : "";
}

KValue plugin_choice_inspect(const char* module, const char* value) {
    KValue result = dc_tree_new();
    char file[PATH_MAX], error[PATH_MAX + 256] = "";
    void* handle = NULL;
    if (!plugin_name_valid(module)) snprintf(error, sizeof error, "\"%s\" is not the name of a module", module);
    else if (!library_path(value, file)) snprintf(error, sizeof error, "\"%s\" is not a name (a-z, 0-9, - and _) or a path", value);
    else if (!is_file(file)) snprintf(error, sizeof error, "%s does not exist", file);
    else if (!(handle = dlopen(file, RTLD_NOW | RTLD_LOCAL))) snprintf(error, sizeof error, "could not open %s: %s", file, dlerror());
    else if (plugin_api_matches(handle, file, error, sizeof error) && !plugin_gives_module(file, module))
        snprintf(error, sizeof error, "%s does not give the module %s", file, module);
    if (error[0]) {
        put_text(result, "error", error);
    } else {
        put_text(result, "file", file);
        put_text(result, "version", plugin_text(handle, "kfn_plugin_version"));
        put_text(result, "description", plugin_text(handle, "kfn_plugin_description"));
    }
    // Sin dlclose, como en plugin_autoload.c: hay bibliotecas que al descargarse pierden memoria.
    return result;
}
