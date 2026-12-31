// !# import de un plugin, y dónde corre el programa (KINTSUGI_PLACE).
#include "internal.h"
#include "kintsugi_lib.h"
#include "plugin_info.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ============================================================================
// Plugins que hay que importar: !# import "fs"
// ============================================================================
//
// console, math y las funciones globales (wait, now, number...) se usan sin
// más. fs, ffi, vm, daemon... solo si el archivo los importa: así se ve
// de qué depende cada archivo. La VM los abre igual que antes, al primer uso.
// Cada archivo importa los suyos (un include o un import no se los pasa).
// Con otro nombre (in files), files.x se reescribe a fs.x en ese archivo y
// files solo vale como objeto (var files = fs). La shell no lo exige.
//
// Los que no son de Kintsugi no están escritos aquí: los
// dice el descriptor que cada plugin deja en la carpeta de plugins
// (NOMBRE.plugin, kit/vm/include/plugin_info.h). Leerlos cuesta, así que solo
// se pregunta por un nombre que no es de Kintsugi ni del propio archivo.

static const PluginModule PLUGIN_MODULES[] = {
    { "fs",      "fs",      true  },
    { "ffi",     "ffi",     true  },
    { "vm",      "vm",      true  },
    { "daemon",  "daemon",  true  },
    { "parallel", "parallel", true },
    { "admin",   "admin",   true  },   // administrar el demonio (ctl/daemon.pz)
    { "console", "console", false },
    { "math",    "math",    false },
};
#define PLUGIN_MODULE_COUNT (sizeof PLUGIN_MODULES / sizeof PLUGIN_MODULES[0])

static const PluginModule* builtin_module(const char* name) {
    for (size_t i = 0; name && i < PLUGIN_MODULE_COUNT; i++) {
        if (strcmp(PLUGIN_MODULES[i].name, name) == 0) return &PLUGIN_MODULES[i];
    }
    return NULL;
}

// El módulo `name` de Kintsugi o de un plugin instalado, si no hay uno de
// lib/ con ese nombre (los de lib/ ganan a los instalados).
static bool plugin_named(const char* name, PluginModule* out) {
    const PluginModule* own = builtin_module(name);
    if (own) {
        *out = *own;
        return true;
    }
    const PluginInfo* info = plugin_info_module(name);
    if (!info || lib_has(name)) return false;
    *out = (PluginModule){ info->module, info->module, true };
    return true;
}

static void note_plugin(const PluginInfo* info) {
    for (size_t i = 0; i < g_program.used_count; i++)
        if (g_program.used[i] == info) return;
    if (info && g_program.used_count < MAX_USED_PLUGINS) g_program.used[g_program.used_count++] = info;
}

bool modules_uses_window(void) {
    for (size_t i = 0; i < g_program.used_count; i++)
        if (g_program.used[i]->window) return true;
    return false;
}

bool modules_by_name(const char* module, const char* function, bool text) {
    for (size_t i = 0; i < g_program.used_count; i++) {
        if (strcmp(g_program.used[i]->module, module) != 0) continue;
        for (size_t k = 0; k < g_program.used[i]->by_name_count; k++)
            if ((text || !g_program.used[i]->by_name_text[k]) && strcmp(g_program.used[i]->by_name[k], function) == 0) return true;
    }
    return false;
}

const char* modules_markup(void) {
    for (size_t i = 0; i < g_program.used_count; i++)
        if (g_program.used[i]->markup) return g_program.used[i]->module;
    // Un archivo de componentes puede no importarlo: el que esté instalado.
    for (size_t i = 0; i < plugin_info_count(); i++)
        if (plugin_info(i)->markup && !plugin_info(i)->shadowed) return plugin_info(i)->module;
    return NULL;
}

// "fs": el plugin, si no hay un módulo de lib/ con ese nombre.
static bool plugin_import(const char* name, PluginModule* out) {
    if (!is_kintsugi_name(name)) return false;
    return !lib_has(name) && plugin_named(name, out);
}

// KINTSUGI_PLACE="the browser: http daemon": se compila para un sitio que
// solo tiene esos módulos (lo pone quien compila para él). false, y lo dice en
// su !# import, si `d` no está. Los de lib/ no se miran: su error saldría en un
// archivo que no es del programa.
static bool place_has(const ModDirective* d, const char* source) {
    const char* place = getenv("KINTSUGI_PLACE");
    const char* colon = place ? strchr(place, ':') : NULL;
    // "a module: *": cualquiera (un módulo del equipo).
    if (!colon || strcmp(colon + 1, " *") == 0 || strncmp(source ? source : "", LIB_PREFIX, LIB_PREFIX_LENGTH) == 0) return true;
    size_t length = strlen(d->path);
    for (const char* p = colon + 1; *p;) {
        p += strspn(p, " ");
        size_t n = strcspn(p, " ");
        if (n == length && strncmp(p, d->path, n) == 0) return true;
        p += n;
    }
    REPORT_ERROR("the module \"%s\" does not exist in %.*s, where this program runs\n"
                 "   Put that part in a module and use it from here:  !# connect \"module\" in name\n",
                 d->path, (int)(colon - place), place);
    return false;
}

static bool is_declaration(int kind) {
    return kind == TOKEN_VAR || kind == TOKEN_LET || kind == TOKEN_CONST || kind == TOKEN_FUNCTION;
}

// Los nombres entre los paréntesis de unos parámetros (no los de a.b).
static void add_params(KValue names, KValue tokens, uint32_t open, uint32_t close) {
    for (uint32_t i = open + 1; i < close; i++) {
        const char* name = identifier_at(tokens, i);
        if (name && kind_at(tokens, i - 1) != TOKEN_DOT && kind_at(tokens, i + 1) != TOKEN_DOT)
            dc_dict_put(names, name, KV_TRUE);
    }
}

// Los demás nombres que el archivo define: parámetros, x = ..., for (x in
// ...), y los de sus !# import y !# connect.
static KValue bound_names(KValue tokens) {
    KValue names = dc_tree_new();
    uint32_t n = dc_array_len(tokens);
    for (uint32_t i = 0; i < n; i++) {
        int kind = kind_at(tokens, i);
        int next = kind_at(tokens, i + 1);
        if (kind == TOKEN_IDENTIFIER) {
            bool field = i > 0 && kind_at(tokens, i - 1) == TOKEN_DOT;
            if (!field && (next == TOKEN_ASSIGN || next == TOKEN_IN || next == TOKEN_ARROW))
                dc_dict_put(names, identifier_at(tokens, i), KV_TRUE);
        } else if (kind == TOKEN_FUNCTION) {
            uint32_t open = next == TOKEN_LEFT_PAREN ? i + 1 : i + 2;
            if (kind_at(tokens, open) == TOKEN_LEFT_PAREN)
                add_params(names, tokens, open, matching(tokens, open, TOKEN_LEFT_PAREN, TOKEN_RIGHT_PAREN));
        } else if (kind == TOKEN_RIGHT_PAREN && next == TOKEN_ARROW) {
            uint32_t open = i;
            for (int depth = 1; open > 0 && depth > 0;) {
                open--;
                if (kind_at(tokens, open) == TOKEN_RIGHT_PAREN) depth++;
                else if (kind_at(tokens, open) == TOKEN_LEFT_PAREN) depth--;
            }
            add_params(names, tokens, open, i);
        } else if (kind == TOKEN_COMPILER_DIRECTIVE) {
            const char* text = token_text(dc_array_get(tokens, i));
            ModDirective d;
            char module[128], alias[128];
            if (parse_connect(text, module, sizeof module, alias, sizeof alias) > 0) dc_dict_put(names, alias, KV_TRUE);
            else if (parse_directive(text, &d) > 0 && d.is_import) dc_dict_put(names, d.alias, KV_TRUE);
        }
    }
    return names;
}

// Los nombres de un archivo, para saber qué módulos usa sin importarlos.
typedef struct {
    KValue imported;   // nombre de módulo (fs, daemon...) -> true
    KValue declared;   // var/let/const/function NOMBRE del archivo
    KValue bound;      // bound_names, o KV_NULL si aún no ha hecho falta
} FileNames;

// ¿Es `name` en i el uso de un plugin sin importar (fs.read...)?
static bool missing_plugin(KValue tokens, uint32_t i, FileNames* names) {
    const char* name = identifier_at(tokens, i);
    if (!name || kind_at(tokens, i + 1) != TOKEN_DOT || (i > 0 && kind_at(tokens, i - 1) == TOKEN_DOT)) return false;
    if (dc_dict_has(names->imported, name) || dc_dict_has(names->declared, name) || is_object_key(tokens, i)) return false;
    const PluginModule* own = builtin_module(name);
    if (own) return own->required;
    // Solo si el nombre no es de nadie se miran los plugins instalados.
    if (kv_is_null(names->bound)) names->bound = bound_names(tokens);
    PluginModule plugin;
    return !dc_dict_has(names->bound, name) && plugin_named(name, &plugin) && plugin.required;
}

// Quita los !# import de plugins, reescribe sus alias y comprueba que cada
// plugin que se usa está importado. Devuelve un array nuevo, o KV_NULL si
// hay un error (los dice todos, uno por módulo).
KValue plugin_pass(KValue tokens, const char* source) {
    uint32_t n = dc_array_len(tokens);
    FileNames names = { .imported = dc_tree_new(), .declared = dc_tree_new(), .bound = KV_NULL };
    KValue aliases = dc_tree_new();    // alias -> nombre de módulo
    KValue out = dc_array_new(n + 4);
    bool ok = true;

    for (uint32_t i = 0; i < n; i++) {
        int kind = kind_at(tokens, i);
        if (is_declaration(kind) && identifier_at(tokens, i + 1))
            dc_dict_put(names.declared, identifier_at(tokens, i + 1), KV_TRUE);
        if (kind != TOKEN_COMPILER_DIRECTIVE) continue;
        token_report_here(dc_array_get(tokens, i));
        ModDirective d;
        if (parse_directive(token_text(dc_array_get(tokens, i)), &d) <= 0) continue;
        if (is_lib_path(d.path)) {   // la forma de antes: !# import "fs"
            REPORT_ERROR("!# %s \"%s\": write only the name: !# %s \"%s\"\n",
                    d.is_import ? "import" : "include", d.path, d.is_import ? "import" : "include",
                    d.path + LIB_PREFIX_LENGTH);
            ok = false;
            continue;
        }
        if (!d.is_import) continue;
        PluginModule plugin;
        if (!plugin_import(d.path, &plugin)) continue;
        if (!place_has(&d, source)) {
            ok = false;
            continue;
        }
        if (!builtin_module(plugin.name)) {
            note_plugin(plugin_info_module(plugin.name));
            dc_dict_put(names.imported, plugin.name, KV_TRUE);
        }
        // Importar daemon da también demonio (y al revés).
        for (size_t k = 0; k < PLUGIN_MODULE_COUNT; k++) {
            if (strcmp(PLUGIN_MODULES[k].imported, plugin.imported) == 0)
                dc_dict_put(names.imported, PLUGIN_MODULES[k].name, KV_TRUE);
        }
        if (strcmp(d.alias, plugin.name) == 0) continue;
        PluginModule taken;
        if (plugin_named(d.alias, &taken)) {
            REPORT_ERROR("'%s' is already the name of a module; use: !# import \"%s\" in %s\n",
                    d.alias, d.path, plugin.name);
            ok = false;
        }
        KValue name = dc_string_new(plugin.name);
        dc_dict_put(aliases, d.alias, name);
        dc_release(name);
    }

    for (uint32_t i = 0; ok && i < n; i++) {
        KValue token = dc_array_get(tokens, i);
        token_report_here(token);
        if (token_kind(token) == TOKEN_COMPILER_DIRECTIVE) {
            ModDirective d;
            PluginModule plugin;
            if (!(parse_directive(token_text(token), &d) > 0 && d.is_import && plugin_import(d.path, &plugin)))
                dc_array_push(out, token);
            else if (strcmp(d.alias, plugin.name) != 0) emit_alias(out, d.alias, plugin.name);
            continue;
        }
        const char* name = identifier_at(tokens, i);
        int before = i > 0 ? kind_at(tokens, i - 1) : 0;
        KValue target = name && before != TOKEN_DOT && !is_object_key(tokens, i)
                      ? dc_dict_get(aliases, name) : KV_NULL;
        if (dc_is_string(target)) {
            // (el var files = fs; del import va directo a out, no pasa por aquí)
            if (is_declaration(before) || is_assign(kind_at(tokens, i + 1))) {
                REPORT_ERROR("'%s' is the name of the imported module %s; use another name\n",
                        name, dc_string_chars(target));
                ok = false;
                break;
            }
            if (kind_at(tokens, i + 1) == TOKEN_DOT) push_token(out, TOKEN_IDENTIFIER, dc_string_chars(target));
            else dc_array_push(out, token);
            continue;
        }
        if (!modules_is_shell() && missing_plugin(tokens, i, &names)) {
            for (uint32_t j = i; j < n; j++) {
                if (!missing_plugin(tokens, j, &names)) continue;
                token_report_here(dc_array_get(tokens, j));
                const char* used = identifier_at(tokens, j);
                const char* member = identifier_at(tokens, j + 2);
                REPORT_ERROR("%s.%s: the module %s is not imported\n"
                             "   Add at the top:  !# import \"%s\"\n",
                             used, member ? member : "", used, used);
                dc_dict_put(names.imported, used, KV_TRUE);   // un error por módulo
            }
            ok = false;
            break;
        }
        dc_array_push(out, token);
    }
    dc_release(names.imported);
    dc_release(names.declared);
    dc_release(names.bound);
    dc_release(aliases);
    if (!ok) {
        dc_release(out);
        return KV_NULL;
    }
    return out;
}

// !# import "x" y no hay ningún módulo x: dónde se buscó y cuáles hay.
void report_not_installed(const char* name) {
    REPORT_ERROR("the module \"%s\" is not installed%s\n   Looked for a plugin that gives it (*.plugin) in:", name,
            getenv("KINTSUGI_LIB") ? " (library from KINTSUGI_LIB)" : "");
    for (size_t i = 0; i < plugin_dir_count(); i++) fprintf(stderr, "%s %s", i ? "," : "", plugin_dir(i));
    for (size_t i = 0; plugin_info_problem(i); i++) fprintf(stderr, "\n   Ignored: %s", plugin_info_problem(i));
    fprintf(stderr, "\n   Modules:");
    for (size_t i = 0; i < PLUGIN_MODULE_COUNT; i++) {
        if (strcmp(PLUGIN_MODULES[i].name, PLUGIN_MODULES[i].imported) == 0)
            fprintf(stderr, "%s %s", i ? "," : "", PLUGIN_MODULES[i].name);
    }
    for (size_t i = 0; i < plugin_info_count(); i++)
        if (!plugin_info(i)->shadowed) fprintf(stderr, ", %s", plugin_info(i)->module);
    for (size_t i = 0; i < kintsugi_lib_count; i++) fprintf(stderr, ", %s", kintsugi_lib_files[i].name);
    fprintf(stderr, "\n   A file of yours: !# import \"./%s.pz\"\n", name);
}
