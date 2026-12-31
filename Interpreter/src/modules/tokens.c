// Los tokens de un archivo: mirarlos y añadir otros.
#include "internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int kind_at(KValue tokens, uint32_t i) {
    return i < dc_array_len(tokens) ? token_kind(dc_array_get(tokens, i)) : 0;
}

void push_token(KValue out, int kind, const char* text) {
    KValue value = text ? dc_string_new(text) : KV_NULL;
    KValue token = token_new(kind, value);
    if (text) dc_release(value);
    dc_array_push(out, token);
    dc_release(token);
}

bool is_identifier(const char* s) {
    if (!s || !(isalpha((unsigned char)*s) || *s == '_')) return false;
    for (s++; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_')) return false;
    return true;
}

static bool is_compound_assign(int kind) {
    return kind == TOKEN_PLUS_ASSIGN || kind == TOKEN_MINUS_ASSIGN || kind == TOKEN_STAR_ASSIGN ||
           kind == TOKEN_SLASH_ASSIGN || kind == TOKEN_PERCENT_ASSIGN;
}

const char* identifier_at(KValue tokens, uint32_t i) {
    if (kind_at(tokens, i) != TOKEN_IDENTIFIER) return NULL;
    return token_text(dc_array_get(tokens, i));
}

bool is_assign(int kind) {
    return kind == TOKEN_ASSIGN || is_compound_assign(kind);
}

// Fin de una cadena de accesos (.campo y [índice]) que empieza en i:
// g.tareas[0].hecha = v asigna dentro de g.tareas.
uint32_t chain_end(KValue tokens, uint32_t i) {
    uint32_t n = dc_array_len(tokens);
    while (i < n) {
        int kind = kind_at(tokens, i);
        if (kind == TOKEN_DOT && kind_at(tokens, i + 1) == TOKEN_IDENTIFIER) i += 2;
        else if (kind == TOKEN_LEFT_BRACKET) i = matching(tokens, i, TOKEN_LEFT_BRACKET, TOKEN_RIGHT_BRACKET) + 1;
        else break;
    }
    return i;
}

// Índice del token que cierra el que abre en `open` (o n si no cierra).
uint32_t matching(KValue tokens, uint32_t open, int open_kind, int close_kind) {
    int depth = 0;
    uint32_t n = dc_array_len(tokens);
    for (uint32_t i = open; i < n; i++) {
        int kind = kind_at(tokens, i);
        if (kind == open_kind) depth++;
        else if (kind == close_kind && --depth == 0) return i;
    }
    return n;
}

bool is_object_key(KValue tokens, uint32_t i) {
    int before = i > 0 ? kind_at(tokens, i - 1) : 0;
    return kind_at(tokens, i + 1) == TOKEN_COLON && (before == TOKEN_LEFT_BRACE || before == TOKEN_COMMA);
}

// var <alias> = <objeto>;
void emit_alias(KValue out, const char* alias, const char* object) {
    push_token(out, TOKEN_VAR, NULL);
    push_token(out, TOKEN_IDENTIFIER, alias);
    push_token(out, TOKEN_ASSIGN, NULL);
    push_token(out, TOKEN_IDENTIFIER, object);
    push_token(out, TOKEN_SEMICOLON, NULL);
}
