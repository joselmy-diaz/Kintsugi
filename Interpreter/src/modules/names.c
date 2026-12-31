// Los nombres de nivel superior de un archivo importado y su nombre oculto.
#include "internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ============================================================================
// import: nombres de nivel superior y renombrado
// ============================================================================

static void add_name(KValue names, KValue order, KValue token) {
    const char* name = token_text(token);
    if (!*name || name[0] == '$' || dc_dict_has(names, name)) return;
    dc_dict_put(names, name, KV_TRUE);
    dc_array_push(order, token_value(token));
}

// Lo que el módulo declara fuera de toda función o bloque: function f,
// var/let/const x, x = ..., for (x in ...).
void collect_names(KValue tokens, KValue names, KValue order) {
    int depth = 0;
    uint32_t n = dc_array_len(tokens);
    for (uint32_t i = 0; i < n; i++) {
        int kind = kind_at(tokens, i);
        if (kind == TOKEN_LEFT_BRACE) { depth++; continue; }
        if (kind == TOKEN_RIGHT_BRACE) { depth--; continue; }
        if (depth != 0) continue;
        if ((kind == TOKEN_FUNCTION || kind == TOKEN_VAR || kind == TOKEN_LET ||
             kind == TOKEN_CONST) && kind_at(tokens, i + 1) == TOKEN_IDENTIFIER) {
            add_name(names, order, dc_array_get(tokens, i + 1));
        } else if (kind == TOKEN_IDENTIFIER && kind_at(tokens, i + 1) == TOKEN_ASSIGN &&
                   (i == 0 || kind_at(tokens, i - 1) != TOKEN_DOT)) {
            add_name(names, order, dc_array_get(tokens, i));
        } else if (kind == TOKEN_FOR && kind_at(tokens, i + 1) == TOKEN_LEFT_PAREN &&
                   kind_at(tokens, i + 2) == TOKEN_IDENTIFIER && kind_at(tokens, i + 3) == TOKEN_IN) {
            add_name(names, order, dc_array_get(tokens, i + 2));
        } else if (kind == TOKEN_CATCH && kind_at(tokens, i + 1) == TOKEN_LEFT_PAREN &&
                   kind_at(tokens, i + 2) == TOKEN_IDENTIFIER) {
            add_name(names, order, dc_array_get(tokens, i + 2));
        } else if (kind == TOKEN_IDENTIFIER && kind_at(tokens, i + 1) == TOKEN_COMMA &&
                   kind_at(tokens, i + 2) == TOKEN_IDENTIFIER && kind_at(tokens, i + 3) == TOKEN_IN) {
            add_name(names, order, dc_array_get(tokens, i));       // for (k, v in ...)
            add_name(names, order, dc_array_get(tokens, i + 2));
        }
    }
}

// Un parámetro desestructurado, function F({titulo, children}), es a la vez
// la clave de las props y una variable local: dentro de esa función no se
// renombra.
typedef struct {
    uint32_t end;
    KValue   names;
} Scope;

static KValue destructured_fields(KValue tokens, uint32_t open_paren, uint32_t close_paren) {
    KValue fields = dc_tree_new();
    int depth = 0;
    for (uint32_t i = open_paren + 1; i < close_paren; i++) {
        int kind = kind_at(tokens, i);
        if (kind == TOKEN_LEFT_BRACE) depth++;
        else if (kind == TOKEN_RIGHT_BRACE) depth--;
        else if (kind == TOKEN_IDENTIFIER && depth > 0) {
            int prev = kind_at(tokens, i - 1);
            if (prev == TOKEN_LEFT_BRACE || prev == TOKEN_COMMA)
                dc_dict_put(fields, token_text(dc_array_get(tokens, i)), KV_TRUE);
        }
    }
    return fields;
}

static bool protected_name(Scope* scopes, int count, const char* name) {
    for (int s = 0; s < count; s++)
        if (dc_dict_has(scopes[s].names, name)) return true;
    return false;
}

void hidden_name(char* out, size_t size, int id, const char* name) {
    snprintf(out, size, "$%d$%s", id, name);
}

void rename_module(KValue tokens, KValue names, int id) {
    uint32_t n = dc_array_len(tokens);
    Scope* scopes = NULL;
    int count = 0, cap = 0;
    char hidden[512];

    for (uint32_t i = 0; i < n; i++) {
        while (count > 0 && scopes[count - 1].end < i) dc_release(scopes[--count].names);
        int kind = kind_at(tokens, i);

        if (kind == TOKEN_FUNCTION) {
            uint32_t paren = i + 1;
            if (kind_at(tokens, paren) == TOKEN_IDENTIFIER) paren++;
            if (kind_at(tokens, paren) == TOKEN_LEFT_PAREN) {
                uint32_t close = matching(tokens, paren, TOKEN_LEFT_PAREN, TOKEN_RIGHT_PAREN);
                KValue fields = destructured_fields(tokens, paren, close);
                if (dc_dict_count(fields) > 0 && kind_at(tokens, close + 1) == TOKEN_LEFT_BRACE) {
                    if (count == cap) {
                        cap = cap ? cap * 2 : 8;
                        scopes = realloc(scopes, (size_t)cap * sizeof *scopes);
                    }
                    scopes[count].end = matching(tokens, close + 1, TOKEN_LEFT_BRACE, TOKEN_RIGHT_BRACE);
                    scopes[count].names = fields;
                    count++;
                } else {
                    dc_release(fields);
                }
            }
            continue;
        }

        if (kind == TOKEN_IDENTIFIER) {
            const char* name = token_text(dc_array_get(tokens, i));
            if (!dc_dict_has(names, name) || protected_name(scopes, count, name)) continue;
            if (i > 0 && kind_at(tokens, i - 1) == TOKEN_DOT) continue;   // x.nombre
            // {nombre: ...}, pero no x ? nombre : y ni case nombre:
            if (is_object_key(tokens, i)) continue;
            hidden_name(hidden, sizeof hidden, id, name);
            KValue value = dc_string_new(hidden);
            KValue token = token_new(TOKEN_IDENTIFIER, value);
            dc_array_set(tokens, i, token);
            dc_release(token);
            dc_release(value);
            continue;
        }

        // Etiquetas de componentes (<Boton/>, <ui.Cabecera/>) y bind={form.name}
        if (kind == TOKEN_TAG_OPEN || kind == TOKEN_TAG_CLOSE || kind == TOKEN_BIND_PATH) {
            const char* tag = token_text(dc_array_get(tokens, i));
            size_t len = strcspn(tag, ".");
            char first[256];
            if (len == 0 || len >= sizeof first) continue;
            memcpy(first, tag, len);
            first[len] = '\0';
            if (!dc_dict_has(names, first) || protected_name(scopes, count, first)) continue;
            char renamed[512];
            snprintf(renamed, sizeof renamed, "$%d$%s", id, tag);
            KValue value = dc_string_new(renamed);
            KValue token = token_new(kind, value);
            dc_array_set(tokens, i, token);
            dc_release(token);
            dc_release(value);
        }
    }
    while (count > 0) dc_release(scopes[--count].names);
    free(scopes);
}
