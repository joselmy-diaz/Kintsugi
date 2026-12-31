// !# connect: módulos del demonio dentro del lenguaje.
#include "internal.h"
#include "logging.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ============================================================================
// !# connect "módulo" in nombre: módulos del demonio dentro del lenguaje
// ============================================================================
//
// Se resuelve al compilar, sobre los tokens:
//   nombre.variable      -> daemon._get("módulo", "variable")      (una copia)
//   nombre.funcion(a, b) -> daemon._call("módulo", "funcion", a, b)
// y declara  !# permission modules.use "módulo".  Los datos del módulo solo
// cambian con sus funciones: asignar nombre.variable = v es un error.

// Nombre del módulo de un .pz, como lo instala kintsugictl install:
// sin carpeta ni extensión, en minúsculas y con '-' por espacios y puntos.
static void module_name_of_file(const char* path, char* out, size_t size) {
    const char* base = strrchr(path, '/');
    base = base ? base + 1 : path;
    snprintf(out, size, "%s", base);
    char* dot = strrchr(out, '.');
    if (dot) *dot = '\0';
    for (char* p = out; *p; p++) {
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
        else if (*p == ' ' || *p == '.') *p = '-';
    }
}

static bool is_own_module(const char* path) {
    KValue tokens = load_tokens(path);
    bool own = false;
    for (uint32_t i = 0; dc_is_array(tokens) && i < dc_array_len(tokens) && !own; i++) {
        if (kind_at(tokens, i) != TOKEN_COMPILER_DIRECTIVE) continue;
        const char *text = token_text(dc_array_get(tokens, i)), *who = modules_export_audience(text);
        own = is_own_permission(text) || !who || *who;
    }
    dc_release(tokens);
    return own;
}

bool handle_connect(ModCtx* ctx, const char* source, const char* text, KValue out, KValue imports) {
    char module[128], alias[128], file[PATH_MAX] = "";
    if (parse_connect(text, module, sizeof module, alias, sizeof alias) < 0) {
        REPORT_ERROR("malformed directive: !#%s\n"
                        "   Usage: !# connect \"module\" in name\n", text);
        return false;
    }
    // "./global.pz": el módulo es ese archivo; al instalar el programa se
    // instala también (como "global").
    size_t len = strlen(module);
    if (len > 3 && strcmp(module + len - 3, ".pz") == 0) {
        char relative[128];
        snprintf(relative, sizeof relative, "%s", module);
        module_name_of_file(relative, module, sizeof module);
        if (!resolve_path(source, relative, file)) {
            REPORT_WARNING("connect did not find %s; the program uses the installed module \"%s\"\n",
                    relative, module);
            file[0] = '\0';
        }
        // El propio módulo (p. ej. un project.pz que lo conecta): no se conecta a sí mismo.
        if (file[0] && ctx->main_source && strcmp(file, ctx->main_source) == 0) return true;
    }
    // Uno con carpetas o del equipo, en un programa que corre aquí: el módulo ya está
    // donde tiene que estar, y va dentro como con !# import. En otro sitio (KINTSUGI_PLACE,
    // el navegador) se queda aquí y se le llama.
    if (file[0] && !getenv("KINTSUGI_PLACE") && is_own_module(file)) {
        ctx->own_module = true;
        ctx->inside_module++;
        bool ok = import_module(ctx, file, module, alias, out, imports);
        ctx->inside_module--;
        ctx->own_module = false;
        return ok;
    }
    if (dc_dict_has(imports, alias)) {
        REPORT_ERROR("'%s' already names an imported file (!# import); use another name\n", alias);
        return false;
    }
    KValue previous = dc_dict_get(ctx->connected, alias);
    if (!kv_is_null(previous) && strcmp(dc_string_chars(previous), module) != 0) {
        REPORT_ERROR("'%s' is already connected to the module \"%s\"\n",
                alias, dc_string_chars(previous));
        return false;
    }
    KValue name = dc_string_new(module);
    dc_dict_put(ctx->connected, alias, name);
    dc_release(name);
    bool known = false;
    for (size_t i = 0; i < g_program.connect_count; i++) known |= strcmp(g_program.connects[i].module, module) == 0;
    if (!known && g_program.connect_count < MAX_CONNECTS) {
        snprintf(g_program.connects[g_program.connect_count].module, sizeof g_program.connects[0].module, "%s", module);
        snprintf(g_program.connects[g_program.connect_count].path, sizeof g_program.connects[0].path, "%s", file);
        g_program.connect_count++;
    }
    LOG_INFO("🔌 connect: %s.x and %s.f(...) use the daemon module \"%s\" (shared; each use asks the daemon)",
             alias, alias, module);
    // El permiso va implícito: lo lee el preprocesador como cualquier otro.
    char permission[192];
    snprintf(permission, sizeof permission, " permission modules.use \"%s\"", module);
    push_token(out, TOKEN_COMPILER_DIRECTIVE, permission);
    return true;
}

// Los métodos que llaman a una función y no pueden esperarla.
static bool runs_a_function(const char* method) {
    static const char* const NAMES[] = { "map", "filter", "forEach", "find", "findIndex", "some", "every", "reduce", "sort", "flatMap" };
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
        if (strcmp(NAMES[i], method) == 0) return true;
    return false;
}

// ¿Se ve en el código que la llamada de `at` no puede esperar al módulo? Al dibujar
// (un {valor} de una etiqueta) o en la función que se da a map, filter... En una
// ventana sí podría, pero el mismo programa fallaría en el navegador.
static bool cannot_wait(KValue tokens, uint32_t at) {
    int depth = 0;
    bool same_part = true;    // sin , ni ; hasta `at`: una => sería la de su función
    bool after_block = false;
    bool in_function = false;
    for (uint32_t i = at; i-- > 0;) {
        int kind = kind_at(tokens, i);
        bool block = after_block;
        after_block = false;
        if (kind == TOKEN_RIGHT_PAREN || kind == TOKEN_RIGHT_BRACKET || kind == TOKEN_RIGHT_BRACE || kind == TOKEN_EXPR_CLOSE) { depth++; continue; }
        if (kind == TOKEN_LEFT_PAREN || kind == TOKEN_LEFT_BRACKET || kind == TOKEN_LEFT_BRACE || kind == TOKEN_EXPR_OPEN) {
            if (depth > 0) {
                after_block = --depth == 0 && kind == TOKEN_LEFT_BRACE;
                continue;
            }
            if (kind == TOKEN_EXPR_OPEN) return !in_function;
            if (kind == TOKEN_LEFT_PAREN) {
                const char* method = i > 1 && kind_at(tokens, i - 2) == TOKEN_DOT ? identifier_at(tokens, i - 1) : NULL;
                if (in_function) return method && runs_a_function(method);
            } else if (in_function) {
                return false;   // guardada en un objeto o una lista: la llamará otro
            }
            same_part = true;
            if (kind != TOKEN_LEFT_BRACE || kind_at(tokens, i - 1) != TOKEN_RIGHT_PAREN) continue;
            // function (...) { : con nombre, no se sabe quién la llama.
            uint32_t open = i - 1;
            for (int parens = 1; open > 0 && parens > 0;) {
                open--;
                if (kind_at(tokens, open) == TOKEN_RIGHT_PAREN) parens++;
                else if (kind_at(tokens, open) == TOKEN_LEFT_PAREN) parens--;
            }
            if (open > 0 && kind_at(tokens, open - 1) == TOKEN_FUNCTION) { in_function = true; i = open - 1; }
            else if (open > 1 && kind_at(tokens, open - 2) == TOKEN_FUNCTION) return false;
            continue;
        }
        if (depth > 0) continue;
        if (kind == TOKEN_SEMICOLON || kind == TOKEN_COMMA) same_part = false;
        else if (kind == TOKEN_ARROW && same_part && !block) in_function = true;
    }
    return false;
}

bool check_wait(KValue tokens, uint32_t at, const char* alias, const char* member) {
    if (!cannot_wait(tokens, at)) return true;
    REPORT_ERROR("%s.%s(...) asks a module, and that cannot wait while drawing or inside map, filter...\n"
                 "   Call it before (in an event or at the start) and keep the result, or do the loop in the module\n", alias, member);
    return false;
}

static void push_module_access(KValue out, const char* function, const char* module, const char* name) {
    push_token(out, TOKEN_IDENTIFIER, "daemon");
    push_token(out, TOKEN_DOT, NULL);
    push_token(out, TOKEN_IDENTIFIER, function);
    push_token(out, TOKEN_LEFT_PAREN, NULL);
    push_token(out, TOKEN_STRING, module);
    push_token(out, TOKEN_COMMA, NULL);
    push_token(out, TOKEN_STRING, name);
}

// Reescribe los usos de los nombres conectados. KV_NULL si hay un error.
KValue rewrite_connected(KValue tokens, KValue connected) {
    uint32_t total = dc_array_len(tokens);
    KValue out = dc_array_new(total + 16);
    for (uint32_t i = 0; i < total; i++) {
        KValue token = dc_array_get(tokens, i);
        token_report_here(token);
        const char* alias = identifier_at(tokens, i);
        KValue module_value = alias ? dc_dict_get(connected, alias) : KV_NULL;
        int before = i > 0 ? kind_at(tokens, i - 1) : 0;
        if (kv_is_null(module_value) || before == TOKEN_DOT) {   // otro nombre, o x.global
            dc_array_push(out, token);
            continue;
        }
        const char* module = dc_string_chars(module_value);
        const char* member = kind_at(tokens, i + 1) == TOKEN_DOT ? identifier_at(tokens, i + 2) : NULL;
        if (member) {
            uint32_t after = i + 3;
            if (kind_at(tokens, after) == TOKEN_LEFT_PAREN) {          // nombre.f(...)
                if (getenv("KINTSUGI_PLACE") && !check_wait(tokens, i, alias, member)) {
                    dc_release(out);
                    return KV_NULL;
                }
                push_module_access(out, "_call", module, member);
                if (kind_at(tokens, after + 1) != TOKEN_RIGHT_PAREN) push_token(out, TOKEN_COMMA, NULL);
                i = after;   // el ( ya se emitió; siguen los argumentos y el )
            } else if (is_assign(kind_at(tokens, chain_end(tokens, after)))) {   // nombre.x = v, nombre.x[0] += v...
                REPORT_ERROR("%s.%s%s = ...: the data of the module \"%s\" only changes "
                                "through its functions (call one, e.g. %s.set_%s(value))\n",
                        alias, member, is_assign(kind_at(tokens, after)) ? "" : "...", module, alias, member);
                dc_release(out);
                return KV_NULL;
            } else {                                                   // nombre.x
                push_module_access(out, "_get", module, member);
                push_token(out, TOKEN_RIGHT_PAREN, NULL);
                i = after - 1;
            }
            continue;
        }
        // {global: 1}: una clave de objeto, no el módulo.
        if (kind_at(tokens, i + 1) == TOKEN_COLON && (before == TOKEN_LEFT_BRACE || before == TOKEN_COMMA)) {
            dc_array_push(out, token);
            continue;
        }
        if (before == TOKEN_VAR || before == TOKEN_LET || before == TOKEN_CONST || before == TOKEN_FUNCTION) {
            REPORT_ERROR("'%s' is the name of the connected module \"%s\"; use another name\n",
                    alias, module);
        } else {
            REPORT_ERROR("'%s' is a connected module, not a value: use %s.variable or %s.function(...)\n",
                    alias, alias, alias);
        }
        dc_release(out);
        return KV_NULL;
    }
    return out;
}
