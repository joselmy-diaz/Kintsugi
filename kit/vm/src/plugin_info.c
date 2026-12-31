// Carpetas de plugins y descriptores NOMBRE.plugin (ver plugin_info.h).
#define _GNU_SOURCE
#include "plugin_info.h"
#include "config.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SUFFIX ".plugin"
#define SUFFIX_LENGTH (sizeof SUFFIX - 1)
#define MAX_DIRS 16            // con PLUGINS_DIR, que siempre está
#define MAX_FILE_SIZE 4096     // de un descriptor
#define MAX_FILES 64           // descriptores por carpeta
#define MAX_INFOS 64
#define MAX_PROBLEMS 16
#define MAX_EXTRAS 32          // órdenes, y plantillas, entre todos

typedef struct {
    PluginExtra item[MAX_EXTRAS];
    size_t      count;
} Extras;

static struct {
    char*  path[MAX_DIRS];
    size_t count;
} dirs;
static pthread_once_t dirs_once = PTHREAD_ONCE_INIT;

static struct {
    PluginInfo info[MAX_INFOS];
    size_t     count;
    char*      problem[MAX_PROBLEMS];
    size_t     problem_count;
    Extras     orders, templates;
} infos;
static pthread_once_t infos_once = PTHREAD_ONCE_INIT;

bool plugin_name_valid(const char* name) {
    if (!name || !*name) return false;
    size_t n = 0;
    for (; name[n]; n++) {
        char c = name[n];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
        if (n + 1 >= PLUGIN_NAME_SIZE) return false;
    }
    return true;
}

// ----------------------------------------------------------------- carpetas

static bool same_dir(const char* a, const char* b) {
    struct stat x, y;
    if (strcmp(a, b) == 0) return true;
    return stat(a, &x) == 0 && stat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

static void add_dir(const char* path) {
    for (size_t i = 0; i < dirs.count; i++)
        if (same_dir(dirs.path[i], path)) return;   // repetida: ya está antes
    char* copy = strdup(path);
    if (copy) dirs.path[dirs.count++] = copy;
}

static void read_dirs(void) {
    // secure_getenv: un programa setuid no abre plugins de quien lo lanza.
    const char* list = secure_getenv("KINTSUGI_PLUGIN_PATH");
    while (list && *list) {
        size_t n = strcspn(list, ":");
        char one[PATH_MAX], real[PATH_MAX];
        if (n > 0 && n < sizeof one && dirs.count < MAX_DIRS - 1) {
            memcpy(one, list, n);
            one[n] = '\0';
            // Absoluta: vale igual si el programa cambia de carpeta.
            add_dir(realpath(one, real) ? real : one);
        }
        list += n;
        if (*list == ':') list++;
    }
    add_dir(PLUGINS_DIR);
}

size_t plugin_dir_count(void) {
    pthread_once(&dirs_once, read_dirs);
    return dirs.count;
}

const char* plugin_dir(size_t i) { return i < plugin_dir_count() ? dirs.path[i] : NULL; }

bool plugin_find_library(const char* name, char* out, size_t size) {
    if (!out || size == 0) return false;
    out[0] = '\0';
    if (!plugin_name_valid(name)) return false;
    char path[PATH_MAX];
    for (size_t i = 0; i < plugin_dir_count(); i++) {
        int n = snprintf(path, sizeof path, "%s/lib%s.so", dirs.path[i], name);
        struct stat st;
        if (n < 0 || (size_t)n >= sizeof path || (size_t)n >= size) continue;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        memcpy(out, path, (size_t)n + 1);
        return true;
    }
    int n = snprintf(out, size, "%s/lib%s.so", PLUGINS_DIR, name);
    if (n < 0 || (size_t)n >= size) out[0] = '\0';
    return false;
}

// ------------------------------------------------------------- descriptores

static void add_problem(const char* file, const char* why) {
    if (infos.problem_count >= MAX_PROBLEMS) return;
    char* text = NULL;
    if (asprintf(&text, "%s: %s", file, why) >= 0) infos.problem[infos.problem_count++] = text;
}

// El módulo se escribe en el código (hello.say): tiene que ser un
// identificador, así que ni '-' ni una cifra delante.
static bool module_name_valid(const char* name) {
    return plugin_name_valid(name) && !strchr(name, '-') && !(name[0] >= '0' && name[0] <= '9');
}

// Todo el archivo en `text` (acabado en '\0'). NULL si va bien; si no, el motivo.
static const char* read_file(const char* path, char text[MAX_FILE_SIZE + 1]) {
    // O_NONBLOCK: abrir una tubería sin nadie al otro lado no se queda esperando.
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return "it cannot be read";
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return "it is not a file";
    }
    size_t n = 0;
    char extra;
    const char* why = NULL;
    for (;;) {
        // Con el búfer lleno se pide un byte más: si lo hay, no cabe.
        ssize_t r = n < MAX_FILE_SIZE ? read(fd, text + n, MAX_FILE_SIZE - n) : read(fd, &extra, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) why = "it cannot be read";
        else if (r > 0 && n >= MAX_FILE_SIZE) why = "it is too large (at most 4096 bytes)";
        if (r <= 0 || why) break;
        n += (size_t)r;
    }
    close(fd);
    if (why) return why;
    text[n] = '\0';
    return memchr(text, '\0', n) ? "it is not a text file" : NULL;
}

static const char* yes_or_no(const char* value, bool* out, const char* why) {
    if (!value || (strcmp(value, "yes") != 0 && strcmp(value, "no") != 0)) return why;
    *out = strcmp(value, "yes") == 0;
    return NULL;
}

// ".page": un punto y letras minúsculas o cifras. .pz y .kbc son de Kintsugi.
static bool extension_valid(const char* text) {
    if (!text || text[0] != '.' || !plugin_name_valid(text + 1) || strlen(text) >= PLUGIN_NAME_SIZE) return false;
    return strcmp(text, ".pz") != 0 && strcmp(text, ".kbc") != 0;
}

static bool add_to(char list[PLUGIN_MAX_LIST][PLUGIN_NAME_SIZE], size_t* count, const char* value) {
    if (*count >= PLUGIN_MAX_LIST) return false;
    snprintf(list[(*count)++], PLUGIN_NAME_SIZE, "%s", value);
    return true;
}

// Lo de `order` y `template`, detrás de la clave: NOMBRE RUTA TEXTO. Con la ruta
// desde `dir`. false si falta algo o no cabe.
static bool add_extra(Extras* list, const char* dir, char* rest) {
    char* save = NULL;
    const char *name = strtok_r(rest, " \t", &save), *path = strtok_r(NULL, " \t", &save);
    const char* summary = path ? save + strspn(save, " \t") : "";
    if (!name || !plugin_name_valid(name) || !*summary || list->count >= MAX_EXTRAS) return false;
    PluginExtra e = { .summary = strdup(summary) };
    snprintf(e.name, sizeof e.name, "%s", name);
    if (asprintf(&e.path, "%s%s%s", path[0] == '/' ? "" : dir, path[0] == '/' ? "" : "/", path) < 0) e.path = NULL;
    if (!e.summary || !e.path) {
        free(e.summary);
        free(e.path);
        return false;
    }
    list->item[list->count++] = e;
    return true;
}

static void drop_extras(Extras* list) {
    while (list->count > 0) {
        free(list->item[--list->count].path);
        free(list->item[list->count].summary);
    }
}

// Pasa a `to` lo de `from`: de cada nombre vale el primero.
static void keep_extras(Extras* to, Extras* from) {
    for (size_t i = 0; i < from->count; i++) {
        bool taken = to->count >= MAX_EXTRAS;
        for (size_t k = 0; !taken && k < to->count; k++) taken = strcmp(to->item[k].name, from->item[i].name) == 0;
        if (taken) {
            free(from->item[i].path);
            free(from->item[i].summary);
        } else {
            to->item[to->count++] = from->item[i];
        }
    }
    from->count = 0;
}

// Las líneas de un descriptor (cambia `text`). NULL si va bien; si no, el motivo.
static const char* parse(char* text, const char* dir, PluginInfo* info, Extras* orders, Extras* templates) {
    char* save = NULL;
    for (char* line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        line[strcspn(line, "#\r")] = '\0';
        char* rest = NULL;
        const char* key = strtok_r(line, " \t", &rest);
        if (!key) continue;
        if (strcmp(key, "order") == 0) {
            if (!add_extra(orders, dir, rest)) return "\"order\" needs a name (a-z, 0-9, _ and -), a program and what it does";
            continue;
        }
        if (strcmp(key, "template") == 0) {
            if (!add_extra(templates, dir, rest)) return "\"template\" needs a name (a-z, 0-9, _ and -), a folder and what it is";
            continue;
        }
        const char* value = strtok_r(NULL, " \t", &rest);
        const char* more = value ? strtok_r(NULL, " \t", &rest) : NULL;
        bool one = value && !more;   // un valor y nada más
        if (strcmp(key, "module") == 0) {
            if (!one || !module_name_valid(value)) return "\"module\" needs one name (a-z, 0-9 and _)";
            if (info->module[0]) return "it has more than one \"module\"";
            snprintf(info->module, sizeof info->module, "%s", value);
        } else if (strcmp(key, "window") == 0) {
            const char* why = yes_or_no(one ? value : NULL, &info->window, "\"window\" is yes or no");
            if (why) return why;
        } else if (strcmp(key, "markup") == 0) {
            const char* why = yes_or_no(one ? value : NULL, &info->markup, "\"markup\" is yes or no");
            if (why) return why;
        } else if (strcmp(key, "confined") == 0) {
            const char* why = yes_or_no(one ? value : NULL, &info->confined, "\"confined\" is yes or no");
            if (why) return why;
        } else if (strcmp(key, "opens") == 0) {
            if (!one || !extension_valid(value)) return "\"opens\" needs one extension, like .page (not .pz or .kbc)";
            if (!add_to(info->opens, &info->opens_count, value)) return "it has too many \"opens\" (at most 8)";
        } else if (strcmp(key, "by_name") == 0) {
            bool only_text = more && strcmp(more, "text") == 0 && !strtok_r(NULL, " \t", &rest);
            if (!value || !plugin_name_valid(value) || (more && !only_text))
                return "\"by_name\" needs one function (a-z, 0-9, _ and -) and, after it, text or nothing";
            if (info->by_name_count < PLUGIN_MAX_LIST) info->by_name_text[info->by_name_count] = only_text;
            if (!add_to(info->by_name, &info->by_name_count, value)) return "it has too many \"by_name\" (at most 8)";
        }
    }
    return info->module[0] || orders->count || templates->count ? NULL : "it has no \"module\"";
}

static const PluginInfo* find_module(const char* module) {
    for (size_t i = 0; i < infos.count; i++)
        if (!infos.info[i].shadowed && strcmp(infos.info[i].module, module) == 0) return &infos.info[i];
    return NULL;
}

// El mismo nombre y módulo que uno de una carpeta anterior: no se puede elegir.
static bool same_plugin(const PluginInfo* info) {
    for (size_t i = 0; i < infos.count; i++)
        if (strcmp(infos.info[i].name, info->name) == 0 && strcmp(infos.info[i].module, info->module) == 0) return true;
    return false;
}

static void read_descriptor(const char* dir, const char* name) {
    char* path = NULL;
    if (asprintf(&path, "%s/%s", dir, name) < 0) return;
    char text[MAX_FILE_SIZE + 1];
    PluginInfo info = { .file = path };
    int n = (int)(strlen(name) - SUFFIX_LENGTH);
    snprintf(info.name, sizeof info.name, "%.*s", n, name);
    const char* why = n < PLUGIN_NAME_SIZE ? read_file(path, text) : "its name is too long";
    Extras orders = { .count = 0 }, templates = { .count = 0 };
    if (!why) why = parse(text, dir, &info, &orders, &templates);
    if (!why && infos.count >= MAX_INFOS) why = "there are too many plugins";
    if (!why) {
        keep_extras(&infos.orders, &orders);
        keep_extras(&infos.templates, &templates);
    }
    drop_extras(&orders);   // los de un descriptor que no vale
    drop_extras(&templates);
    if (why) add_problem(path, why);
    else if (!info.module[0]) { /* solo añade órdenes o plantillas */ }
    else if (!same_plugin(&info)) {
        info.shadowed = find_module(info.module) != NULL;
        infos.info[infos.count++] = info;
        return;
    }
    free(path);   // no vale, o una carpeta anterior ya lo tiene
}

static int is_descriptor(const struct dirent* e) {
    size_t n = strlen(e->d_name);
    return e->d_name[0] != '.' && n > SUFFIX_LENGTH && strcmp(e->d_name + n - SUFFIX_LENGTH, SUFFIX) == 0;
}

static int by_name(const struct dirent** a, const struct dirent** b) {
    return strcmp((*a)->d_name, (*b)->d_name);   // sin el idioma del usuario: siempre el mismo orden
}

static void read_infos(void) {
    for (size_t i = 0; i < plugin_dir_count(); i++) {
        struct dirent** files = NULL;
        int n = scandir(dirs.path[i], &files, is_descriptor, by_name);
        for (int k = 0; k < n; k++) {
            if (k < MAX_FILES) read_descriptor(dirs.path[i], files[k]->d_name);
            free(files[k]);
        }
        if (n > MAX_FILES) add_problem(dirs.path[i], "too many .plugin files; only the first 64 are read");
        free(files);
    }
}

size_t plugin_info_count(void) {
    pthread_once(&infos_once, read_infos);
    return infos.count;
}

const PluginInfo* plugin_info(size_t i) { return i < plugin_info_count() ? &infos.info[i] : NULL; }

const PluginInfo* plugin_info_module(const char* module) {
    return module && plugin_info_count() > 0 ? find_module(module) : NULL;
}

static bool is_document(const PluginInfo* info, const char* text) {
    size_t length = text ? strlen(text) : 0;
    for (size_t i = 0; i < info->opens_count; i++) {
        size_t n = strlen(info->opens[i]);
        if (length >= n && strcmp(text + length - n, info->opens[i]) == 0) return true;
    }
    return false;
}

const PluginInfo* plugin_info_opens(const char* path) {
    for (size_t i = 0; i < plugin_info_count(); i++)
        if (!infos.info[i].shadowed && is_document(&infos.info[i], path)) return &infos.info[i];
    return NULL;
}

const PluginExtra* plugin_info_order(size_t i) {
    plugin_info_count();   // que estén leídos
    return i < infos.orders.count ? &infos.orders.item[i] : NULL;
}

const PluginExtra* plugin_info_template(size_t i) {
    plugin_info_count();
    return i < infos.templates.count ? &infos.templates.item[i] : NULL;
}

const char* plugin_info_problem(size_t i) {
    plugin_info_count();   // que estén leídos
    return i < infos.problem_count ? infos.problem[i] : NULL;
}
