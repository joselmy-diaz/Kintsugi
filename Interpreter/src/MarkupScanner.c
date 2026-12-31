#include "MarkupScanner.h"
#include "ScanText.h"
#include "TokenClassifier.h"
#include "piece.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ==================== LECTURA ====================

typedef struct {
    KValue tokens;
    KValue source;
    CodeScanner scan_code;   // para lo de dentro de {...}
    const char* prefix;   // lo ya leído de source que falta por ver
    bool   has_pending;
    char   pending;
    bool   failed;
} MarkupScan;

static bool next_char(MarkupScan* s, char* c) {
    if (s->has_pending) {
        s->has_pending = false;
        *c = s->pending;
        return true;
    }
    if (s->prefix && *s->prefix) {
        *c = *s->prefix++;
        return true;
    }
    return dc_buffer_read(s->source, c, 1);
}

static void emit_text_token(MarkupScan* s, int kind, const char* text) {
    KValue value = text ? dc_string_new(text) : KV_NULL;
    KValue tok = token_new(kind, value);
    dc_array_push(s->tokens, tok);
    dc_release(tok);
    dc_release(value);
}

static void emit_value_token(MarkupScan* s, int kind, KValue value) {
    KValue tok = token_new(kind, value);
    dc_array_push(s->tokens, tok);
    dc_release(tok);
}

static bool fail(MarkupScan* s, const char* message, const char* detail) {
    if (!s->failed) {
        // El token de error lleva la línea por la que va el escaneo.
        emit_text_token(s, TOKEN_ERROR, message);
        KValue here = dc_array_get(s->tokens, dc_array_len(s->tokens) - 1);
        token_report(here, TOKEN_REPORT_ERROR, "Markup error: %s%s%s", message, detail ? ": " : "", detail ? detail : "");
    }
    s->failed = true;
    return false;
}

static bool is_name_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}

// Nombres de etiqueta y atributo: md:padding, data-x, Modulo.Componente.
static bool is_name_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '-' || c == ':' || c == '.';
}

// Lee un nombre que empieza por `first`; deja en `after` el carácter siguiente.
// Los de las utilidades llevan además "/" (bg-primary/50, salvo en "/>") y
// "[...]" (w-[300], bg-[#ff8800]).
static bool read_name(MarkupScan* s, char first, Text* name, char* after) {
    text_clear(name);
    text_push(name, first);
    char c;
    while (next_char(s, &c)) {
        if (c == '[') {
            text_push(name, c);
            while (next_char(s, &c) && c != ']' && c != '>' && !isspace((unsigned char)c)) text_push(name, c);
            if (c != ']') return fail(s, "missing ] in a name", text_chars(name));
            text_push(name, c);
            continue;
        }
        if (c == '/') {
            char d;
            if (!next_char(s, &d)) break;
            s->has_pending = true;
            s->pending = d;
            if (d == '>') {
                *after = c;
                return true;
            }
            text_push(name, c);
            continue;
        }
        if (!is_name_char(c)) {
            *after = c;
            return true;
        }
        text_push(name, c);
    }
    return fail(s, "the markup ends inside a name", text_chars(name));
}

static bool skip_space(MarkupScan* s, char* c) {
    while (isspace((unsigned char)*c)) {
        if (!next_char(s, c)) return fail(s, "the markup ends before the tag is closed", NULL);
    }
    return true;
}

// Dentro de una etiqueta: espacios y comentarios /* ... */ y // ... entre
// los atributos (como en JSX). Deja en *c el primer carácter que no lo es.
static bool skip_tag_space(MarkupScan* s, char* c) {
    for (;;) {
        if (!skip_space(s, c)) return false;
        if (*c != '/') return true;
        char d;
        if (!next_char(s, &d)) return fail(s, "the markup ends before the tag is closed", NULL);
        if (d == '*') {
            char prev = 0;
            bool closed = false;
            while (!closed && next_char(s, c)) {
                closed = prev == '*' && *c == '/';
                prev = *c;
            }
            if (!closed) return fail(s, "missing */ at the end of a comment", NULL);
        } else if (d == '/') {
            while (next_char(s, c) && *c != '\n') {}
        } else {
            s->has_pending = true;   // era "/>": se lee otra vez
            s->pending = d;
            return true;
        }
        if (!next_char(s, c)) return fail(s, "the markup ends before the tag is closed", NULL);
    }
}

// ==================== EXPRESIONES {...} ====================

// Lee hasta la llave que cierra (respeta strings y llaves anidadas) y
// tokeniza el código con el escáner normal.
static bool scan_expression(MarkupScan* s) {
    Text code = { 0 };
    CodeNesting nesting = { .open = "{", .depth = 1 };
    bool closed = false;
    char c;
    while (!closed && next_char(s, &c)) {
        closed = code_nesting_feed(&nesting, c);
        if (!closed) text_push(&code, c);
    }
    if (!closed) {
        text_free(&code);
        return fail(s, "missing } closing a markup expression", NULL);
    }

    emit_text_token(s, TOKEN_EXPR_OPEN, NULL);
    KValue app = dc_tree_new();
    KValue buffer = dc_buffer_new(code.len + 1);
    dc_buffer_write(buffer, text_chars(&code), code.len);
    s->scan_code(app, buffer);
    KValue inner = dc_dict_get(app, "tokens");
    uint32_t count = dc_is_array(inner) ? dc_array_len(inner) : 0;
    for (uint32_t i = 0; i < count; i++) dc_array_push(s->tokens, dc_array_get(inner, i));
    dc_release(buffer);
    dc_release(app);
    text_free(&code);
    emit_text_token(s, TOKEN_EXPR_CLOSE, NULL);
    return true;
}

// ==================== TEXTO ENTRE ETIQUETAS ====================

// Igual que JSX: las líneas se recortan salvo el borde que toca una etiqueta
// o una expresión en la misma línea, se quitan las vacías y se unen con un
// espacio. "Hola {x}" conserva el espacio; un salto con sangría desaparece.
static void flush_text(MarkupScan* s, Text* raw) {
    if (raw->len == 0) return;
    Text clean = { 0 };
    const char* data = text_chars(raw);
    size_t line_start = 0;
    bool first_line = true;
    for (size_t i = 0; i <= raw->len; i++) {
        if (i < raw->len && data[i] != '\n') continue;
        bool last_line = i == raw->len;
        size_t a = line_start, b = i;
        if (!first_line) while (a < b && isspace((unsigned char)data[a])) a++;
        if (!last_line) while (b > a && isspace((unsigned char)data[b - 1])) b--;
        if (b > a) {
            if (clean.len > 0) text_push(&clean, ' ');
            for (size_t k = a; k < b; k++) text_push(&clean, data[k]);
        }
        first_line = false;
        line_start = i + 1;
    }
    bool only_space = true;
    for (size_t i = 0; i < clean.len; i++) {
        if (!isspace((unsigned char)clean.data[i])) only_space = false;
    }
    if (clean.len > 0 && !only_space) emit_text_token(s, TOKEN_MARKUP_TEXT, text_chars(&clean));
    text_free(&clean);
    text_clear(raw);
}

// ==================== ELEMENTOS ====================

static bool skip_comment(MarkupScan* s) {
    // Ya se leyó "<!". Se espera "--" y se salta hasta "-->".
    char a, b;
    if (!next_char(s, &a) || !next_char(s, &b) || a != '-' || b != '-')
        return fail(s, "malformed markup comment (use <!-- ... -->)", NULL);
    int dashes = 0;
    char c;
    while (next_char(s, &c)) {
        if (c == '>' && dashes >= 2) return true;
        dashes = c == '-' ? dashes + 1 : 0;
    }
    return fail(s, "missing --> at the end of a comment", NULL);
}

static bool scan_element_at(MarkupScan* s, char first);
static bool scan_fragment(MarkupScan* s);

static bool scan_children(MarkupScan* s, const char* tag) {
    Text raw = { 0 };
    char c;
    bool ok = true;
    while (ok) {
        if (!next_char(s, &c)) {
            ok = fail(s, "missing closing tag", tag);
            break;
        }
        if (c == '{') {
            flush_text(s, &raw);
            ok = scan_expression(s);
        } else if (c == '<') {
            flush_text(s, &raw);
            char d;
            if (!next_char(s, &d)) {
                ok = fail(s, "missing closing tag", tag);
            } else if (d == '/') {
                Text name = { 0 };
                char after = 0, first = 0;
                ok = next_char(s, &first) && skip_space(s, &first);
                if (ok && first == '>') after = '>';   // </>
                else ok = ok && is_name_start(first) && read_name(s, first, &name, &after) && skip_space(s, &after);
                if (ok && after != '>') ok = fail(s, "malformed closing tag", text_chars(&name));
                if (ok && strcmp(text_chars(&name), tag) != 0) {
                    char detail[160];
                    snprintf(detail, sizeof detail, "<%s> is closed with </%s>", tag, text_chars(&name));
                    ok = fail(s, "opening and closing tags do not match", detail);
                }
                if (ok) emit_text_token(s, TOKEN_TAG_CLOSE, text_chars(&name));
                text_free(&name);
                break;
            } else if (d == '!') {
                ok = skip_comment(s);
            } else if (d == '>') {
                ok = scan_fragment(s);
            } else if (is_name_start(d)) {
                ok = scan_element_at(s, d);
            } else {
                ok = fail(s, "expected a tag after <", tag);
            }
        } else {
            text_push(&raw, c);
        }
    }
    text_free(&raw);
    return ok;
}

// <>...</> (el `<>` ya está leído).
static bool scan_fragment(MarkupScan* s) {
    emit_text_token(s, TOKEN_FRAGMENT_OPEN, NULL);
    return scan_children(s, "");
}

static bool scan_attribute_value(MarkupScan* s, const char* name) {
    char c;
    if (!next_char(s, &c) || !skip_space(s, &c)) return false;
    // bind={nombre}: se enlaza la variable, no su valor; se pasa su nombre.
    // colors={nombre} igual (el texto con colores de un <textarea> puede ser
    // un archivo entero, más largo que un atributo).
    // bind={form.name} enlaza el campo de un objeto.
    bool bind = strcmp(name, "bind") == 0;
    bool by_name = bind || strcmp(name, "colors") == 0;
    if (c == '{' && by_name) {
        Text var = { 0 };
        bool closed = false;
        while (!closed && next_char(s, &c)) {
            if (c == '}') closed = true;
            else if (c != ' ' && c != '\t') text_push(&var, c);
        }
        const char* v = text_chars(&var);
        bool valid = closed && v && v[0] && is_name_start(v[0]);
        for (const char* p = v; valid && *p; p++) {
            if (bind && *p == '.') valid = is_name_start(p[1]);
            else if (!isalnum((unsigned char)*p) && *p != '_') valid = false;
        }
        if (valid) emit_text_token(s, bind ? TOKEN_BIND_PATH : TOKEN_STRING, v);
        text_free(&var);
        if (valid) return true;
        return fail(s, bind ? "bind expects a variable or a field: bind={name} or bind={form.name}"
                                                 : "colors expects a variable name: colors={name}", name);
    }
    // En un script, bind solo con llaves: bind="x" sería un texto, no la variable.
    if (bind) return fail(s, "bind expects a variable or a field: bind={name} or bind={form.name}", name);
    if (strcmp(name, "colors") == 0) return fail(s, "colors expects a variable name: colors={name}", name);
    if (c == '{') return scan_expression(s);
    if (c != '"' && c != '\'') return fail(s, "invalid attribute value (use \"text\" or {expression})", name);
    char quote = c;
    Text value = { 0 };
    bool closed = false;
    while (!closed && next_char(s, &c)) {
        if (c == quote) closed = true;
        else text_push(&value, c);
    }
    if (!closed) {
        text_free(&value);
        return fail(s, "missing quote closing an attribute", name);
    }
    emit_text_token(s, TOKEN_STRING, text_chars(&value));
    text_free(&value);
    return true;
}

static bool scan_element_at(MarkupScan* s, char first) {
    Text tag = { 0 };
    Text attr = { 0 };
    char c = 0;
    bool ok = read_name(s, first, &tag, &c);
    if (ok) emit_text_token(s, TOKEN_TAG_OPEN, text_chars(&tag));
    while (ok) {
        ok = skip_tag_space(s, &c);
        if (!ok) break;
        if (c == '/') {
            char d;
            ok = next_char(s, &d) && d == '>';
            if (!ok) ok = fail(s, "expected /> at the end of the tag", text_chars(&tag));
            else emit_text_token(s, TOKEN_TAG_SELF_CLOSE, NULL);
            break;
        }
        if (c == '>') {
            emit_text_token(s, TOKEN_TAG_END, NULL);
            ok = scan_children(s, text_chars(&tag));
            break;
        }
        if (c == '{') {   // {...props}: los atributos de un objeto
            uint32_t at = dc_array_len(s->tokens) + 1;
            ok = scan_expression(s);
            if (ok && token_kind(dc_array_get(s->tokens, at)) != TOKEN_ELLIPSIS)
                ok = fail(s, "between the attributes, braces need three dots: {...props}", text_chars(&tag));
            if (ok && !next_char(s, &c)) ok = fail(s, "the markup ends inside a tag", text_chars(&tag));
            continue;
        }
        // 2xl:p-4 empieza por cifra; -translate-x-4 y -rotate-6, por "-".
        if (!is_name_start(c) && !isdigit((unsigned char)c) && c != '-') {
            ok = fail(s, "unexpected character in the tag", text_chars(&tag));
            break;
        }
        char after = 0;
        ok = read_name(s, c, &attr, &after) && skip_space(s, &after);
        if (!ok) break;
        emit_text_token(s, TOKEN_ATTR_NAME, text_chars(&attr));
        if (after == '=') {
            ok = scan_attribute_value(s, text_chars(&attr));
            if (ok && !next_char(s, &c)) ok = fail(s, "the markup ends inside a tag", text_chars(&tag));
        } else {
            // Atributo sin valor: <text selectable> equivale a selectable={true}
            emit_text_token(s, TOKEN_EXPR_OPEN, NULL);
            emit_value_token(s, TOKEN_TRUE, KV_TRUE);
            emit_text_token(s, TOKEN_EXPR_CLOSE, NULL);
            c = after;
        }
    }
    text_free(&tag);
    text_free(&attr);
    return ok;
}

bool markup_scan_element(KValue tokens, KValue source, CodeScanner scan_code, char first) {
    MarkupScan s = { .tokens = tokens, .source = source, .scan_code = scan_code };
    return scan_element_at(&s, first);
}

bool markup_scan_fragment(KValue tokens, KValue source, CodeScanner scan_code, const char* prefix) {
    MarkupScan s = { .tokens = tokens, .source = source, .scan_code = scan_code, .prefix = prefix };
    return scan_fragment(&s);
}

bool markup_can_start(KValue tokens) {
    uint32_t n = dc_array_len(tokens);
    if (n == 0) return true;
    switch (token_kind(dc_array_get(tokens, n - 1))) {
        // Después de un operando, `<` es "menor que".
        case TOKEN_IDENTIFIER: case TOKEN_NUMBER: case TOKEN_FLOAT: case TOKEN_STRING:
        case TOKEN_RIGHT_PAREN: case TOKEN_RIGHT_BRACKET:
        case TOKEN_TRUE: case TOKEN_FALSE: case TOKEN_NULL: case TOKEN_UNDEFINED:
        case TOKEN_THIS: case TOKEN_TAG_CLOSE: case TOKEN_TAG_SELF_CLOSE:
            return false;
        default:
            return true;
    }
}
