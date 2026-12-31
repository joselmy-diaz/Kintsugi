// Escáner de los scripts .pz: convierte el texto en tokens.
//
// Lee carácter a carácter y cada carácter lo atiende la función del bloque
// actual (nombre, número, cadena, símbolos, comentario, directiva). Si una
// función devuelve false, el carácter cierra su bloque y se vuelve a atender
// con el bloque nuevo.

#include "../include/Scanner.h"
#include "../include/TokenClassifier.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "piece.h"
#include "MarkupScanner.h"
#include "ScanText.h"

typedef struct {
    KValue      tokens;
    KValue      buffer;
    BlockType   block;      // bloque actual
    const char* releases;   // qué cierra el bloque (cadena de la tabla de tokens)
    size_t      matched;    // cuántos caracteres de `releases` ya coincidieron
    bool        escape;     // dentro de una cadena, el anterior fue '\'
    Text        text;       // lo acumulado del token actual
    Text        replay;     // caracteres que hay que volver a leer
    size_t      replay_pos;
    CodeNesting template;   // dentro de `...`: qué hay abierto
} Scanner;

// ==================== TOKENS ====================

// Añade un token nuevo al array (el array guarda la referencia).
static void push_new_token(KValue tokens, int kind, KValue value) {
    KValue tok = token_new(kind, value);
    dc_array_push(tokens, tok);
    dc_release(tok);
}

static void push_text_token(Scanner* s, int kind) {
    KValue v = dc_string_new_len(text_chars(&s->text), s->text.len);
    push_new_token(s->tokens, kind, v);
    dc_release(v);
    text_clear(&s->text);
}

// Un entero que no cabe en 64 bits se guarda como double (antes se saturaba
// a 9223372036854775807).
static KValue integer_literal(const char* text) {
    errno = 0;
    long long v = strtoll(text, NULL, 10);
    if (errno == ERANGE) return kv_double(strtod(text, NULL));
    return kv_int(v);
}

// ==================== CLASIFICADOR DE CARACTERES ====================

static inline BlockType classify(unsigned char c) {
    static const char table[128] = {
        [0 ... 32] = NO_BLOCK,
        ['0' ... '9'] = NUMBER_BLOCK,
        ['A' ... 'Z'] = CALL_BLOCK,
        ['a' ... 'z'] = CALL_BLOCK,
        ['!' ... '/'] = SYMBOL_BLOCK,
        [':' ... '@'] = SYMBOL_BLOCK,
        ['[' ... '^'] = SYMBOL_BLOCK,
        ['_'] = CALL_BLOCK,            // parte de los nombres (_x, a_b)
        ['`'] = SYMBOL_BLOCK,
        ['{' ... '~'] = SYMBOL_BLOCK
    };
    return c < 127 ? (BlockType)table[c] : NO_BLOCK;
}

// ¿Este carácter completa lo que cierra el bloque? (p. ej. "*/" o "\n")
static bool closes_block(Scanner* s, char c) {
    const char* end = s->releases ? s->releases : "";
    if (!end[0]) return false;
    if (c == end[s->matched]) {
        if (end[++s->matched] == '\0') {
            s->matched = 0;
            return true;
        }
        return false;
    }
    s->matched = (c == end[0]) ? 1 : 0;
    if (s->matched == 1 && end[1] == '\0') {
        s->matched = 0;
        return true;
    }
    return false;
}

static void enter_block(Scanner* s, const Block* block) {
    s->block = block->typeB;
    s->releases = block->releases;
    s->matched = 0;
    s->escape = false;
    if (block->typeB == TEMPLATE_BLOCK) s->template = (CodeNesting){ .open = "`", .depth = 1 };
}

// ==================== UN BLOQUE POR FUNCIÓN ====================
// Devuelven true si se quedaron con el carácter; false si hay que volver a
// atenderlo con el bloque nuevo.

static bool scan_none(Scanner* s, char c) {
    s->block = classify((unsigned char)c);
    if (s->block == NO_BLOCK) return true;
    text_clear(&s->text);
    return false;
}

static bool scan_comment(Scanner* s, char c) {
    if (closes_block(s, c)) s->block = NO_BLOCK;
    return true;
}

// Directiva (!# include ...): hasta el fin de la línea.
static bool scan_directive(Scanner* s, char c) {
    if (c != '\n' && c != '\0') {
        text_push(&s->text, c);
        return true;
    }
    if (s->text.len > 0) push_text_token(s, TOKEN_COMPILER_DIRECTIVE);
    s->block = NO_BLOCK;
    return true;
}

// 0xff, 0b1010: tras el 0 y la letra. Dígitos que no valen, un error.
static bool scan_radix(Scanner* s, char c) {
    if (isalnum((unsigned char)c)) {
        text_push(&s->text, c);
        return true;
    }
    if (c == '_') return true;
    const char* digits = text_chars(&s->text) + 2;
    int base = tolower((unsigned char)digits[-1]) == 'x' ? 16 : 2;
    char* end = NULL;
    errno = 0;
    unsigned long long v = strtoull(digits, &end, base);
    bool ok = *digits && !*end && errno != ERANGE;
    push_new_token(s->tokens, ok ? TOKEN_NUMBER : TOKEN_ERROR,
                   v > (unsigned long long)INT64_MAX ? kv_double((double)v) : kv_int((int64_t)v));
    if (!ok) token_report(dc_array_get(s->tokens, dc_array_len(s->tokens) - 1), TOKEN_REPORT_ERROR,
                          "%s is not a number", text_chars(&s->text));
    text_clear(&s->text);
    s->block = NO_BLOCK;
    return false;
}

// 1e3, 2.5e-7: la e (y el signo) es del número si detrás hay cifras. Aquí se
// mira solo la letra: si luego no las hay, strtod la deja fuera.
static bool scan_exponent(Scanner* s, char c) {
    const char* text = text_chars(&s->text);
    char last = s->text.len ? text[s->text.len - 1] : 0;
    bool open = last == 'e' || last == 'E';
    if ((c == 'e' || c == 'E') && !strpbrk(text, "eE") && isdigit((unsigned char)last)) {
        text_push(&s->text, c);
        s->block = NUMBERF_BLOCK;
        return true;
    }
    if (open && (c == '+' || c == '-')) {
        text_push(&s->text, c);
        return true;
    }
    return false;
}

// 1_000_000: el _ entre cifras solo separa.
static bool scan_separator(const Scanner* s, char c) {
    return c == '_' && s->text.len && isdigit((unsigned char)text_chars(&s->text)[s->text.len - 1]);
}

static bool scan_integer(Scanner* s, char c) {
    if (s->text.len == 1 && text_chars(&s->text)[0] == '0' && (c == 'x' || c == 'X' || c == 'b' || c == 'B')) {
        text_push(&s->text, c);
        s->block = RADIX_BLOCK;
        return true;
    }
    if (scan_exponent(s, c) || scan_separator(s, c)) return true;
    if (c == '.') {
        text_push(&s->text, c);
        s->block = NUMBERF_BLOCK;
        return true;
    }
    if (classify((unsigned char)c) == NUMBER_BLOCK) {
        text_push(&s->text, c);
        return true;
    }
    push_new_token(s->tokens, TOKEN_NUMBER, integer_literal(text_chars(&s->text)));
    text_clear(&s->text);
    s->block = NO_BLOCK;
    return false;
}

static bool scan_float(Scanner* s, char c) {
    if (scan_exponent(s, c) || scan_separator(s, c)) return true;
    if (classify((unsigned char)c) == NUMBER_BLOCK) {
        text_push(&s->text, c);
        return true;
    }
    char* end = NULL;
    double v = strtod(text_chars(&s->text), &end);
    if (strpbrk(text_chars(&s->text), "eE") && *end) {   // 1e, 1e+
        push_new_token(s->tokens, TOKEN_ERROR, KV_NULL);
        token_report(dc_array_get(s->tokens, dc_array_len(s->tokens) - 1), TOKEN_REPORT_ERROR,
                     "%s is not a number", text_chars(&s->text));
    } else {
        // 1e3 es el entero 1000 (vale en for i in 1e3 y como índice).
        bool whole = strpbrk(text_chars(&s->text), "eE") && v < 9007199254740992.0 && v == (double)(int64_t)v;
        if (whole) push_new_token(s->tokens, TOKEN_NUMBER, kv_int((int64_t)v));
        else push_new_token(s->tokens, TOKEN_FLOAT, kv_double(v));
    }
    text_clear(&s->text);
    s->block = NO_BLOCK;
    return false;
}

static char escaped_char(char c) {
    switch (c) {
        case 'n': return '\n';
        case 't': return '\t';
        case 'r': return '\r';
        case '0': return '\0';
        case 'e': return '\x1b';   // ESC: colores y secuencias de la terminal
        default:  return c;     // \\ \" \' y cualquier otro: el carácter
    }
}

static bool scan_string(Scanner* s, char c) {
    // El escape va antes que el cierre: "a\"b" no termina en la comilla.
    if (s->escape) {
        text_push(&s->text, escaped_char(c));
        s->escape = false;
        return true;
    }
    if (c == '\\') {
        s->escape = true;
        return true;
    }
    if (closes_block(s, c)) {
        push_text_token(s, TOKEN_STRING);
        s->block = NO_BLOCK;
        return true;
    }
    text_push(&s->text, c);
    return true;
}

static void push_symbol(Scanner* s, int kind) { push_new_token(s->tokens, kind, KV_NULL); }

// `hola ${n}`: ["hola ", (n)].join(""), con lo que ya hay (un null no deja
// nada). Sin ${...} es un texto normal, que puede ocupar varias líneas.
static void push_template(Scanner* s) {
    Text raw = s->text;
    s->text = (Text){0};
    bool parts = false;
    for (size_t i = 0; i < raw.len; i++) {
        char c = raw.data[i];
        if (c == '\\' && i + 1 < raw.len) {
            text_push(&s->text, escaped_char(raw.data[++i]));
            continue;
        }
        if (c != '$' || i + 1 >= raw.len || raw.data[i + 1] != '{') {
            text_push(&s->text, c);
            continue;
        }
        size_t start = i + 2, end = start;
        CodeNesting code = { .open = "{", .depth = 1 };
        while (end < raw.len && !code_nesting_feed(&code, raw.data[end])) end++;
        push_symbol(s, parts ? TOKEN_COMMA : TOKEN_LEFT_BRACKET);
        parts = true;
        push_text_token(s, TOKEN_STRING);
        KValue app = dc_tree_new();
        KValue buffer = dc_buffer_new(end - start + 1);
        dc_buffer_write(buffer, raw.data + start, end - start);
        scannerAr(app, buffer);
        KValue inner = dc_dict_get(app, "tokens");
        uint32_t count = dc_is_array(inner) ? dc_array_len(inner) : 0;
        if (count > 0) {   // ${}: nada
            push_symbol(s, TOKEN_COMMA);
            push_symbol(s, TOKEN_LEFT_PAREN);
            for (uint32_t k = 0; k < count; k++) dc_array_push(s->tokens, dc_array_get(inner, k));
            push_symbol(s, TOKEN_RIGHT_PAREN);
        }
        dc_release(buffer);
        dc_release(app);
        i = end;
    }
    if (parts) push_symbol(s, TOKEN_COMMA);
    push_text_token(s, TOKEN_STRING);
    if (parts) {
        push_symbol(s, TOKEN_RIGHT_BRACKET);
        push_symbol(s, TOKEN_DOT);
        text_push(&s->text, 'j'); text_push(&s->text, 'o'); text_push(&s->text, 'i'); text_push(&s->text, 'n');
        push_text_token(s, TOKEN_IDENTIFIER);
        push_symbol(s, TOKEN_LEFT_PAREN);
        push_text_token(s, TOKEN_STRING);
        push_symbol(s, TOKEN_RIGHT_PAREN);
    }
    free(raw.data);
}

static bool scan_template(Scanner* s, char c) {
    if (code_nesting_feed(&s->template, c)) {
        push_template(s);
        s->block = NO_BLOCK;
    } else {
        text_push(&s->text, c);
    }
    return true;
}

// Nombre o palabra clave: letras, '_' y dígitos (x1, a_b2c).
static bool scan_name(Scanner* s, char c) {
    BlockType cls = classify((unsigned char)c);
    if (cls == CALL_BLOCK || cls == NUMBER_BLOCK) {
        text_push(&s->text, c);
        return true;
    }
    if (s->text.len > 0) {
        KValue keyword = keyword_search(text_chars(&s->text));
        if (!kv_is_null(keyword)) {
            // El de la tabla es compartido: una copia con su línea.
            KValue tok = token_at_position(keyword);
            dc_array_push(s->tokens, tok);
            dc_release(tok);
            text_clear(&s->text);
        } else {
            push_text_token(s, TOKEN_IDENTIFIER);
        }
    }
    s->block = cls;
    return false;
}

// `<>` donde empieza una expresión: marcado sin caja. `rest` es lo que sigue
// en la racha de símbolos y `next` el carácter que la cortó: aún son suyos.
static void scan_fragment(Scanner* s, const char* rest, char next) {
    Text prefix = {0};
    for (const char* r = rest; *r; r++) text_push(&prefix, *r);
    text_push(&prefix, next);
    for (size_t i = s->replay_pos; i < s->replay.len; i++) text_push(&prefix, s->replay.data[i]);
    text_clear(&s->replay);
    s->replay_pos = 0;
    markup_scan_fragment(s->tokens, s->buffer, scannerAr, text_chars(&prefix));
    free(prefix.data);
    text_clear(&s->text);
    s->block = NO_BLOCK;
}

// Convierte la racha de símbolos acumulada en tokens. Devuelve true si uno de
// ellos abre un bloque (cadena, comentario...): lo que sigue se relee dentro.
static bool flush_symbols(Scanner* s, char next) {
    const char* input = text_chars(&s->text);
    size_t pos = 0;
    while (input[pos]) {
        if (input[pos] == '<' && input[pos + 1] == '>' && markup_can_start(s->tokens)) {
            scan_fragment(s, input + pos + 2, next);
            return true;
        }
        int len;
        KValue token = token_search(&input[pos], &len);
        if (kv_is_null(token)) {
            pos++;
            continue;
        }
        const Block* block = block_get(token);
        if (!block) {
            KValue tok = token_at_position(token);   // copia con su línea
            dc_array_push(s->tokens, tok);
            dc_release(tok);
            pos += (size_t)len;
            continue;
        }
        enter_block(s, block);
        // ("->") o (x);//nota: el resto de la racha y el carácter actual son
        // contenido del bloque.
        Text pending = {0};
        for (const char* r = input + pos + len; *r; r++) text_push(&pending, *r);
        text_push(&pending, next);
        for (size_t i = s->replay_pos; i < s->replay.len; i++) text_push(&pending, s->replay.data[i]);
        free(s->replay.data);
        s->replay = pending;
        s->replay_pos = 0;
        text_clear(&s->text);
        return true;
    }
    text_clear(&s->text);
    return false;
}

// `<` pegado a una letra donde empieza una expresión: marcado.
static bool try_markup(Scanner* s, char c) {
    if (!isalpha((unsigned char)c)) return false;
    uint32_t ntok = dc_array_len(s->tokens);
    if (ntok == 0 || token_kind(dc_array_get(s->tokens, ntok - 1)) != TOKEN_LESS) return false;
    KValue less = dc_array_pop(s->tokens);
    if (markup_can_start(s->tokens)) {
        dc_release(less);
        markup_scan_element(s->tokens, s->buffer, scannerAr, c);
        s->block = NO_BLOCK;
        return true;
    }
    dc_array_push(s->tokens, less);
    dc_release(less);
    return false;
}

static bool scan_symbols(Scanner* s, char c) {
    BlockType cls = classify((unsigned char)c);
    if (cls == SYMBOL_BLOCK) {
        text_push(&s->text, c);
        return true;
    }
    if (flush_symbols(s, c)) return true;
    if (try_markup(s, c)) return true;
    s->block = cls;
    return false;
}

// ==================== LECTURA ====================

typedef bool (*BlockScanner)(Scanner*, char);

static const BlockScanner block_scanners[] = {
    [NO_BLOCK]      = scan_none,
    [COMMENT_BLOCK] = scan_comment,
    [MENTION_BLOCK] = scan_directive,
    [NUMBER_BLOCK]  = scan_integer,
    [NUMBERF_BLOCK] = scan_float,
    [RADIX_BLOCK]   = scan_radix,
    [STRING_BLOCK]  = scan_string,
    [CALL_BLOCK]    = scan_name,
    [SYMBOL_BLOCK]  = scan_symbols,
    [TEMPLATE_BLOCK] = scan_template,
};

static void scan_char(Scanner* s, char c) {
    while (!block_scanners[s->block](s, c)) {}
}

// Siguiente carácter: primero lo pendiente de releer, luego el búfer y al
// final un '\n' de más que cierra el último token.
static bool next_char(Scanner* s, char* c, bool* eof_flushed) {
    if (s->replay_pos < s->replay.len) {
        *c = s->replay.data[s->replay_pos++];
        return true;
    }
    text_clear(&s->replay);
    s->replay_pos = 0;
    if (dc_buffer_read(s->buffer, c, 1)) return true;
    if (*eof_flushed) return false;
    *eof_flushed = true;
    *c = '\n';
    return true;
}

// ==================== SCANNER PRINCIPAL ====================

void scannerAr(KValue thisApp, KValue buffer) {
    if (!token_tables_init()) return;

    Scanner s = { .buffer = buffer, .block = NO_BLOCK };
    s.tokens = dc_array_new(10);
    dc_dict_put(thisApp, "tokens", s.tokens);
    dc_release(s.tokens);   // thisApp guarda la referencia

    // Cada token sabe su línea (para los errores y el depurador).
    KValue file = dc_dict_get(thisApp, "file");
    TokenPosition previous = token_position_begin(buffer, dc_is_string(file) ? dc_string_chars(file) : NULL);

    bool eof_flushed = false;
    char c;
    while (next_char(&s, &c, &eof_flushed)) scan_char(&s, c);
    if (s.block == TEMPLATE_BLOCK) {
        push_symbol(&s, TOKEN_ERROR);
        token_report(dc_array_get(s.tokens, dc_array_len(s.tokens) - 1), TOKEN_REPORT_ERROR,
                     "missing ` at the end of a text");
    }
    token_position_end(previous);

    free(s.text.data);
    free(s.replay.data);
}
