// De dónde sale cada archivo: la biblioteca de Kintsugi, las rutas y los que se
// leyeron en esta compilación.
#include "internal.h"
#include "kintsugi_lib.h"
#include "Scanner.h"
#include "Sugar.h"
#include <ctype.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ------------------------------------------------- módulos de Kintsugi
// !# import "time": un nombre solo (sin .pz ni ./) es un módulo de Kintsugi:
// un plugin (fs, uno instalado...: ver plugin_pass) o la biblioteca estándar
// (kintsugi_lib.h): "time" es lib/time.pz, dentro del binario o, con
// KINTSUGI_LIB, en esa carpeta. Un archivo propio lleva .pz o una ruta.
// Por dentro, la ruta de un módulo de la biblioteca es "time".

bool is_lib_path(const char* path) { return path && strncmp(path, LIB_PREFIX, LIB_PREFIX_LENGTH) == 0; }

// Solo letras, cifras, '_', '-' y '/' entre partes (sin "..", sin ruta absoluta).
static bool lib_name_ok(const char* name) {
    if (!*name || *name == '/') return false;
    for (const char* p = name; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '-' || *p == '/')) return false;
        if (*p == '/' && (p[1] == '/' || p[1] == '\0')) return false;
    }
    return true;
}

static bool ends_with_pz(const char* path) {
    size_t length = strlen(path);
    return length > 3 && strcmp(path + length - 3, ".pz") == 0;
}

// "time", "ctl/init": un módulo de Kintsugi, no un archivo.
bool is_kintsugi_name(const char* path) {
    return path && *path != '.' && !ends_with_pz(path) && !is_lib_path(path) && lib_name_ok(path);
}

// El texto del módulo en un buffer nuevo, o KV_NULL si no existe.
static KValue lib_buffer(const char* name) {
    const char* folder = getenv("KINTSUGI_LIB");
    if (folder && *folder) {
        char file[PATH_MAX];
        snprintf(file, sizeof file, "%s/%s.pz", folder, name);
        KValue buffer = dc_buffer_new(4096);
        if (dc_buffer_read_file(buffer, file)) return buffer;
        dc_release(buffer);
        return KV_NULL;
    }
    for (size_t i = 0; i < kintsugi_lib_count; i++) {
        if (strcmp(kintsugi_lib_files[i].name, name) != 0) continue;
        KValue buffer = dc_buffer_new(kintsugi_lib_files[i].length + 1);
        dc_buffer_write(buffer, kintsugi_lib_files[i].text, kintsugi_lib_files[i].length);
        return buffer;
    }
    return KV_NULL;
}

bool lib_has(const char* name) {
    KValue buffer = lib_buffer(name);
    bool found = !kv_is_null(buffer);
    dc_release(buffer);
    return found;
}

#define SERVED "/served"

// KINTSUGI_PLACE="a module: ...": lo pone ctl/module.pz.
bool place_is_module(void) {
    const char* place = getenv("KINTSUGI_PLACE");
    return place && strncmp(place, "a module:", 9) == 0;
}

// "time" -> "time" en out, si el módulo existe. Desde un módulo de
// la biblioteca, una ruta relativa ("util.pz") es otro módulo de la
// biblioteca en la misma carpeta.
static bool resolve_lib(const char* source, const char* rel, char out[PATH_MAX]) {
    char name[PATH_MAX];
    if (is_kintsugi_name(rel)) {
        snprintf(name, sizeof name, "%s", rel);
    } else {
        const char* base = source + LIB_PREFIX_LENGTH;
        const char* slash = strrchr(base, '/');
        snprintf(name, sizeof name, "%.*s%s", slash ? (int)(slash - base + 1) : 0, base, rel);
    }
    size_t length = strlen(name);
    if (length > 3 && strcmp(name + length - 3, ".pz") == 0) name[length - 3] = '\0';
    if (!lib_name_ok(name)) return false;
    // En un módulo que atiende a otros (kintsugictl module), NOMBRE/served, si lo hay.
    size_t used = strlen(name);
    if (place_is_module() && is_kintsugi_name(rel) && used + sizeof SERVED <= sizeof name) {
        strcpy(name + used, SERVED);
        if (!lib_has(name)) name[used] = '\0';
    }
    if (!lib_has(name)) return false;
    snprintf(out, PATH_MAX, LIB_PREFIX "%s", name);
    return true;
}

// Uno con /served es solo para módulos: en un programa andaría en su ventana, y no en
// el navegador.
bool only_for_modules(const char* name) {
    char served[PATH_MAX];
    return is_kintsugi_name(name) && (size_t)snprintf(served, sizeof served, "%s" SERVED, name) < sizeof served && lib_has(served);
}

// Ruta relativa al archivo que tiene la directiva (o al directorio actual).
bool resolve_path(const char* source, const char* rel, char out[PATH_MAX]) {
    if (is_kintsugi_name(rel) || (is_lib_path(source) && rel[0] != '/')) return resolve_lib(source, rel, out);
    char joined[PATH_MAX * 2];
    if (rel[0] == '/' || !source || !*source) {
        snprintf(joined, sizeof joined, "%s", rel);
    } else {
        char dir[PATH_MAX];
        snprintf(dir, sizeof dir, "%s", source);
        snprintf(joined, sizeof joined, "%s/%s", dirname(dir), rel);
    }
    return realpath(joined, out) != NULL;
}

KValue scan_text(KValue buffer, const char* path) {
    KValue meta = dc_tree_new();
    KValue file = dc_string_new(path);   // los tokens saben de qué archivo salen
    dc_dict_put(meta, "file", file);
    dc_release(file);
    scannerAr(meta, buffer);
    KValue tokens = dc_dict_get(meta, "tokens");
    tokens = dc_is_array(tokens) ? sugar_expand(tokens) : KV_NULL;
    dc_release(meta);
    return tokens;
}

KValue load_tokens(const char* path) {
    KValue buffer = KV_NULL;
    if (is_lib_path(path)) {
        buffer = lib_buffer(path + LIB_PREFIX_LENGTH);
        if (kv_is_null(buffer)) return KV_NULL;
    } else {
        modules_note_source(path);
        buffer = dc_buffer_new(4096);
        if (!dc_buffer_read_file(buffer, path)) {
            dc_release(buffer);
            return KV_NULL;
        }
    }
    KValue tokens = scan_text(buffer, path);
    dc_release(buffer);
    return tokens;
}
