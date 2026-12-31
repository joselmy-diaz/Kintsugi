#include "MarkupCheck.h"
#include "Modules.h"
#include "TokenClassifier.h"
#include "kintsugi_plugin_api.h"
#include "piece.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    KValue   tokens;
    uint32_t count;
    KValue   roots;   // elementos de los que no se sabe dónde acaban puestos
    KValue   found;   // los errores: [token, mensaje, ...], en el orden del programa
} Walk;

static struct {
    bool   on;
    KValue files;     // los que tienen errores
    KValue told;      // "archivo:línea:mensaje" ya dichos
} g_check = { .files = KV_NULL, .told = KV_NULL };

void markup_check_enable(bool on) {
    g_check.on = on;
    if (!on) return;
    dc_release(g_check.files);
    g_check.files = dc_array_new(0);
}
bool markup_check_enabled(void) { return g_check.on; }
KValue markup_check_files(void) { return g_check.files; }

static KValue token_at(const Walk* w, uint32_t i) { return i < w->count ? dc_array_get(w->tokens, i) : KV_NULL; }
static int kind_of(const Walk* w, uint32_t i) { return token_kind(token_at(w, i)); }

static void put(KValue object, const char* key, KValue value) {
    dc_dict_put(object, key, value);
    dc_release(value);
}

static void push(KValue array, KValue value) {
    dc_array_push(array, value);
    dc_release(value);
}

static bool is_component(const char* tag) {
    return isupper((unsigned char)tag[0]) || tag[0] == '$' || strchr(tag, '.') != NULL;
}

// Un solo token con un valor: {18}, {"fill"}, {true}, {null}.
static bool literal(KValue token, KValue* value) {
    switch (token_kind(token)) {
        case TOKEN_STRING: case TOKEN_NUMBER: case TOKEN_FLOAT: *value = token_value(token); return true;
        case TOKEN_TRUE: *value = KV_TRUE; return true;
        case TOKEN_FALSE: *value = KV_FALSE; return true;
        case TOKEN_NULL: *value = KV_NULL; return true;
        default: return false;
    }
}

static KValue read_element(Walk* w, uint32_t* at);

// Los elementos de un trozo de código, hasta `end`.
static void scan_code(Walk* w, uint32_t at, uint32_t end) {
    while (at < end) {
        if (kind_of(w, at) != TOKEN_TAG_OPEN) { at++; continue; }
        KValue element = read_element(w, &at);
        if (!is_component(dc_string_chars(dc_dict_get(element, "tag")))) dc_array_push(w->roots, element);
        dc_release(element);
    }
}

// *at, en EXPR_OPEN: lo deja detrás de su EXPR_CLOSE. true si es un literal.
static bool read_expression(Walk* w, uint32_t* at, KValue* value) {
    uint32_t open = *at, end = open + 1;
    for (int depth = 1; end < w->count; end++) {
        int kind = kind_of(w, end);
        if (kind == TOKEN_EXPR_OPEN) depth++;
        else if (kind == TOKEN_EXPR_CLOSE && --depth == 0) break;
    }
    *at = end + 1;
    if (end == open + 2 && literal(token_at(w, open + 1), value)) return true;
    scan_code(w, open + 1, end);
    return false;
}

static void read_children(Walk* w, uint32_t* at, KValue children) {
    while (*at < w->count) {
        KValue token = token_at(w, *at);
        switch (token_kind(token)) {
            case TOKEN_TAG_CLOSE:
                ++*at;
                return;
            case TOKEN_FRAGMENT_OPEN:
                ++*at;
                read_children(w, at, children);
                break;
            case TOKEN_TAG_OPEN: {
                KValue child = read_element(w, at);
                // Lo que da un componente, y dónde pone a sus hijos, no se sabe.
                if (!is_component(dc_string_chars(dc_dict_get(child, "tag")))) dc_array_push(children, child);
                dc_release(child);
                break;
            }
            case TOKEN_EXPR_OPEN: {
                KValue value = KV_NULL;
                if (read_expression(w, at, &value) && dc_is_string(value)) dc_array_push(children, value);
                break;
            }
            default:
                if (token_kind(token) == TOKEN_MARKUP_TEXT) dc_array_push(children, token_value(token));
                ++*at;
        }
    }
}

// {tag, token, attributes: [{name, value} | {name, unknown} | {spread}], children: [elemento | texto]}
static KValue read_element(Walk* w, uint32_t* at) {
    const char* tag = token_text(token_at(w, *at));
    KValue element = dc_tree_new(), attributes = dc_array_new(4);
    KValue children = is_component(tag) ? (dc_retain(w->roots), w->roots) : dc_array_new(4);
    put(element, "tag", dc_string_new(tag));
    dc_dict_put(element, "token", kv_int(*at));
    dc_dict_put(element, "attributes", attributes);
    if (!is_component(tag)) dc_dict_put(element, "children", children);
    ++*at;
    for (bool open = true; open && *at < w->count;) {
        int kind = kind_of(w, *at);
        if (kind == TOKEN_ATTR_NAME) {
            KValue one = dc_tree_new(), value = KV_NULL;
            put(one, "name", dc_string_new(token_text(token_at(w, *at))));
            ++*at;
            bool known = true;
            if (kind_of(w, *at) == TOKEN_EXPR_OPEN) known = read_expression(w, at, &value);
            else value = token_value(token_at(w, (*at)++));   // "texto" o bind={nombre}
            if (known) dc_dict_put(one, "value", value);
            else dc_dict_put(one, "unknown", KV_TRUE);
            // atributo={null} es como no escribirlo.
            if (!known || !kv_is_null(value)) dc_array_push(attributes, one);
            dc_release(one);
        } else if (kind == TOKEN_EXPR_OPEN) {   // {...props}
            KValue one = dc_tree_new(), ignored;
            dc_dict_put(one, "spread", KV_TRUE);
            push(attributes, one);
            read_expression(w, at, &ignored);
        } else {
            open = false;
            ++*at;
            if (kind == TOKEN_TAG_END) read_children(w, at, children);
        }
    }
    dc_release(attributes);
    dc_release(children);
    return element;
}

static void note_file(const char* file) {
    for (uint32_t i = 0; i < dc_array_len(g_check.files); i++)
        if (strcmp(dc_string_chars(dc_array_get(g_check.files, i)), file) == 0) return;
    push(g_check.files, dc_string_new(file));
}

static uint32_t found_token(const Walk* w, uint32_t i) { return (uint32_t)kv_to_int64(dc_array_get(w->found, i)); }

static void report(void* data, KValue element, const char* message) {
    const Walk* w = data;
    KValue at = dc_dict_get(element, "token");
    if (!kv_is_int(at) || !message) return;
    // Los de dentro de una expresión llegan antes: cada uno, en su sitio.
    uint32_t i = dc_array_len(w->found);
    push(w->found, KV_NULL);
    push(w->found, KV_NULL);
    for (; i > 0 && found_token(w, i - 2) > (uint32_t)kv_to_int64(at); i -= 2) {
        dc_array_set(w->found, i, dc_array_get(w->found, i - 2));
        dc_array_set(w->found, i + 1, dc_array_get(w->found, i - 1));
    }
    KValue text = dc_string_new(message);
    dc_array_set(w->found, i, at);
    dc_array_set(w->found, i + 1, text);
    dc_release(text);
}

static void tell(KValue token, const char* message) {
    const char* file = token_file_name(token_file(token));
    char key[1024];
    snprintf(key, sizeof key, "%s:%u:%s", file ? file : "", token_line(token), message);
    if (file) note_file(file);
    if (dc_dict_has(g_check.told, key)) return;
    dc_dict_put(g_check.told, key, KV_TRUE);
    token_report(token, TOKEN_REPORT_ERROR, "%s", message);
}

void markup_check(KValue tokens) {
    if (!dc_is_dict(g_check.told)) g_check.told = dc_tree_new();
    Walk w = { .tokens = tokens, .count = dc_array_len(tokens), .roots = dc_array_new(8), .found = dc_array_new(0) };
    scan_code(&w, 0, w.count);
    // El plugin se abre solo si hay algo que preguntarle.
    const char* module = dc_array_len(w.roots) > 0 ? modules_markup() : NULL;
    KPluginCheckMarkup check = module ? (KPluginCheckMarkup)plugin_autoload_symbol(module, KFN_PLUGIN_CHECK_MARKUP_SYMBOL) : NULL;
    for (uint32_t i = 0; check && i < dc_array_len(w.roots); i++) check(dc_array_get(w.roots, i), report, &w);
    for (uint32_t i = 0; i < dc_array_len(w.found); i += 2)
        tell(token_at(&w, found_token(&w, i)), dc_string_chars(dc_array_get(w.found, i + 1)));
    dc_release(w.found);
    dc_release(w.roots);
}
