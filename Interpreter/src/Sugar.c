// Ver Sugar.h. Las palabras reservadas que son nombres de campos y dos
// pasadas: primero los nombres (objetos abreviados,
// desestructurar y ?.) y luego las llaves que faltan en if, while y for.

#include "Sugar.h"
#include "TokenClassifier.h"
#include "piece.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NO_MATCH UINT32_MAX
// if (a) if (b) if (c)...: más hondo no se añaden llaves (error de sintaxis).
#define MAX_NESTED_BODIES 200

typedef struct {
    KValue    tokens;
    uint32_t  count;
    uint32_t* match;     // para cada ( [ { y {expresión}: dónde cierra (NO_MATCH: no cierra); y al revés
    KValue    out;
    unsigned  nested;
} Sugar;

static int kind_at(const Sugar* s, uint32_t i) {
    return i < s->count ? token_kind(dc_array_get(s->tokens, i)) : 0;
}

static bool opens(int kind) {
    return kind == TOKEN_LEFT_PAREN || kind == TOKEN_LEFT_BRACKET || kind == TOKEN_LEFT_BRACE ||
           kind == TOKEN_EXPR_OPEN || kind == TOKEN_KEY_OPEN;
}

static bool closes(int kind) {
    return kind == TOKEN_RIGHT_PAREN || kind == TOKEN_RIGHT_BRACKET || kind == TOKEN_RIGHT_BRACE ||
           kind == TOKEN_EXPR_CLOSE;
}

static void copy(Sugar* s, uint32_t i) { dc_array_push(s->out, dc_array_get(s->tokens, i)); }

// Un token nuevo con el sitio (archivo y línea) de `where`.
static void add(Sugar* s, uint32_t where, int kind, KValue value) {
    KValue token = token_like(dc_array_get(s->tokens, where), kind, value);
    dc_array_push(s->out, token);
    dc_release(token);
}

static void add_name(Sugar* s, uint32_t where, const char* name) {
    KValue value = dc_string_new(name);
    add(s, where, TOKEN_IDENTIFIER, value);
    dc_release(value);
}

static bool begin(Sugar* s, KValue tokens) {
    *s = (Sugar){ .tokens = tokens, .count = dc_array_len(tokens) };
    s->match = malloc((s->count + 1) * sizeof *s->match);
    uint32_t* open = malloc((s->count + 1) * sizeof *open);
    s->out = dc_array_new(s->count + 16);
    if (!s->match || !open) {
        free(open);
        return false;
    }
    uint32_t depth = 0;
    for (uint32_t i = 0; i < s->count; i++) {
        s->match[i] = NO_MATCH;
        int kind = kind_at(s, i);
        if (opens(kind)) open[depth++] = i;
        else if (closes(kind) && depth > 0) {
            s->match[i] = open[--depth];
            s->match[open[depth]] = i;
        }
    }
    free(open);
    return true;
}

// ==================== PRIMERA PASADA: NOMBRES ====================

typedef enum { FRAME_OTHER, FRAME_OBJECT, FRAME_PARAMS, FRAME_SWITCH } FrameKind;

// `switch` y `case` no son palabras reservadas: solo cuentan en
// switch (v) { case a: ... }. Aquí se marcan y la gramática ya no duda.
static bool is_word(const Sugar* s, uint32_t i, const char* word) {
    return kind_at(s, i) == TOKEN_IDENTIFIER && strcmp(token_text(dc_array_get(s->tokens, i)), word) == 0;
}

// Dónde está la { de un switch que empieza en i, o NO_MATCH.
static uint32_t switch_brace(const Sugar* s, uint32_t i) {
    if (!is_word(s, i, "switch") && kind_at(s, i) != TOKEN_SWITCH) return NO_MATCH;
    int before = i > 0 ? kind_at(s, i - 1) : 0;
    if (before == TOKEN_DOT || before == TOKEN_FUNCTION || kind_at(s, i + 1) != TOKEN_LEFT_PAREN) return NO_MATCH;
    uint32_t close = s->match[i + 1];
    return close != NO_MATCH && kind_at(s, close + 1) == TOKEN_LEFT_BRACE ? close + 1 : NO_MATCH;
}

// `try`, `catch` y `throw` tampoco son palabras reservadas: solo cuentan donde
// empieza una sentencia (try { ... } catch (e) { ... }, throw x;).
static bool starts_statement(const Sugar* s, uint32_t i) {
    switch (i > 0 ? kind_at(s, i - 1) : TOKEN_SEMICOLON) {
        case TOKEN_SEMICOLON: case TOKEN_LEFT_BRACE: case TOKEN_RIGHT_BRACE: case TOKEN_RIGHT_PAREN:
        case TOKEN_ELSE: case TOKEN_COLON: case TOKEN_COMPILER_DIRECTIVE:
            return true;
        default:
            return false;
    }
}

static bool is_try(const Sugar* s, uint32_t i) {
    return (is_word(s, i, "try") || kind_at(s, i) == TOKEN_TRY) && kind_at(s, i + 1) == TOKEN_LEFT_BRACE &&
           s->match[i + 1] != NO_MATCH && starts_statement(s, i);
}

// El catch del try que empieza en i, o NO_MATCH.
static uint32_t catch_of(const Sugar* s, uint32_t i) {
    uint32_t at = s->match[i + 1] + 1;
    return is_word(s, at, "catch") || kind_at(s, at) == TOKEN_CATCH ? at : NO_MATCH;
}

static bool is_catch(const Sugar* s, uint32_t i) {
    if (i == 0 || !is_word(s, i, "catch") || kind_at(s, i - 1) != TOKEN_RIGHT_BRACE) return false;
    uint32_t open = s->match[i - 1];
    return open != NO_MATCH && open > 0 && is_try(s, open - 1);
}

static bool is_throw(const Sugar* s, uint32_t i) {
    if (!is_word(s, i, "throw") || !starts_statement(s, i)) return false;
    switch (kind_at(s, i + 1)) {   // aquí es una variable que se llama así
        case TOKEN_ASSIGN: case TOKEN_PLUS_ASSIGN: case TOKEN_MINUS_ASSIGN: case TOKEN_STAR_ASSIGN:
        case TOKEN_SLASH_ASSIGN: case TOKEN_PERCENT_ASSIGN: case TOKEN_PLUS_PLUS: case TOKEN_MINUS_MINUS:
        case TOKEN_DOT: case TOKEN_COMMA: case TOKEN_COLON: case TOKEN_SEMICOLON:
        case TOKEN_RIGHT_BRACE: case TOKEN_RIGHT_PAREN:
            return false;
        default:
            return true;
    }
}

// ¿Puede empezar una etiqueta tras este token?
static bool before_label(int kind) {
    return kind == TOKEN_LEFT_BRACE || kind == TOKEN_RIGHT_BRACE || kind == TOKEN_SEMICOLON || kind == TOKEN_COLON;
}

// ¿La `{` de la posición i abre un objeto (y no un bloque o un patrón)?
static FrameKind brace_kind(const Sugar* s, uint32_t i, FrameKind outer) {
    if (outer == FRAME_PARAMS) return FRAME_OTHER;   // f({a, b}): ya son nombres
    uint32_t open = i > 0 && kind_at(s, i - 1) == TOKEN_RIGHT_PAREN ? s->match[i - 1] : NO_MATCH;
    if (open != NO_MATCH && open > 0 && switch_brace(s, open - 1) == i) return FRAME_SWITCH;
    if (i > 0 && (is_try(s, i - 1) || is_catch(s, i - 1))) return FRAME_OTHER;
    switch (i > 0 ? kind_at(s, i - 1) : TOKEN_SEMICOLON) {
        case TOKEN_SEMICOLON: case TOKEN_LEFT_BRACE: case TOKEN_RIGHT_BRACE: case TOKEN_RIGHT_PAREN:
        case TOKEN_ELSE: case TOKEN_ARROW: case TOKEN_COMPILER_DIRECTIVE:
            return FRAME_OTHER;
        default:
            return FRAME_OBJECT;
    }
}

static FrameKind paren_kind(const Sugar* s, uint32_t i) {
    int before = i > 0 ? kind_at(s, i - 1) : 0;
    bool function = before == TOKEN_FUNCTION ||
                    (before == TOKEN_IDENTIFIER && i > 1 && kind_at(s, i - 2) == TOKEN_FUNCTION);
    bool arrow = s->match[i] != NO_MATCH && kind_at(s, s->match[i] + 1) == TOKEN_ARROW;
    return function || arrow ? FRAME_PARAMS : FRAME_OTHER;
}

static void expand_names(Sugar* s, uint32_t from, uint32_t to, FrameKind outer);

// Un `var {a, b: x, c = 2} = v;` abierto: al llegar a su `;` se declaran
// los nombres a partir de la variable escondida.
typedef struct {
    uint32_t keyword, open;   // var/let/const y la { o [ del patrón
    uint32_t end;             // el ; de su sentencia
} Pattern;

static void hidden_name(const Sugar* s, uint32_t keyword, char* out, size_t size) {
    snprintf(out, size, "$d%u_%u", token_file(dc_array_get(s->tokens, keyword)), keyword);
}

// El ; que cierra la sentencia que sigue en i, o NO_MATCH.
static uint32_t statement_end(const Sugar* s, uint32_t i, uint32_t to) {
    while (i < to) {
        int kind = kind_at(s, i);
        if (kind == TOKEN_SEMICOLON) return i;
        if (closes(kind)) return NO_MATCH;
        if (opens(kind)) {
            if (s->match[i] == NO_MATCH) return NO_MATCH;
            i = s->match[i];
        }
        i++;
    }
    return NO_MATCH;
}

static void declare_fields(Sugar* s, const Pattern* p) {
    char hidden[48];
    hidden_name(s, p->keyword, hidden, sizeof hidden);
    int keyword = kind_at(s, p->keyword);
    bool array = kind_at(s, p->open) == TOKEN_LEFT_BRACKET;
    uint32_t close = s->match[p->open];
    int64_t index = 0;
    for (uint32_t i = p->open + 1; i < close; index++) {
        // Hasta la coma: [...] nombre [: otro] [= valor]
        uint32_t end = i;
        while (end < close && kind_at(s, end) != TOKEN_COMMA) {
            if (opens(kind_at(s, end)) && s->match[end] != NO_MATCH) end = s->match[end];
            end++;
        }
        if (end == i) {   // [, b]: un hueco
            i = end + 1;
            continue;
        }
        bool rest = array && kind_at(s, i) == TOKEN_ELLIPSIS;
        uint32_t key = rest ? i + 1 : i;
        uint32_t name = !array && kind_at(s, key + 1) == TOKEN_COLON ? key + 2 : key;
        uint32_t after = name + 1;
        bool fallback = !rest && kind_at(s, after) == TOKEN_ASSIGN && after + 1 < end;
        if (kind_at(s, key) != TOKEN_IDENTIFIER || kind_at(s, name) != TOKEN_IDENTIFIER ||
            (!fallback && after != end)) {
            token_report(dc_array_get(s->tokens, i), TOKEN_REPORT_ERROR,
                         "this pattern can only have names: var {a, b: other, c = 1} = value; or var [a, b, ...rest] = value;");
            add(s, i, TOKEN_ERROR, KV_NULL);
            return;
        }
        add(s, name, keyword, KV_NULL);
        copy(s, name);
        add(s, name, TOKEN_ASSIGN, KV_NULL);
        add_name(s, name, hidden);
        if (rest || (array && fallback)) {
            // slice no se queja si el arreglo es más corto.
            add(s, name, TOKEN_DOT, KV_NULL);
            add_name(s, name, "slice");
            add(s, name, TOKEN_LEFT_PAREN, KV_NULL);
            add(s, name, TOKEN_NUMBER, kv_int(index));
            if (!rest) {
                add(s, name, TOKEN_COMMA, KV_NULL);
                add(s, name, TOKEN_NUMBER, kv_int(index + 1));
            }
            add(s, name, TOKEN_RIGHT_PAREN, KV_NULL);
            if (!rest) {
                add(s, name, TOKEN_DOT, KV_NULL);
                add_name(s, name, "pop");
                add(s, name, TOKEN_LEFT_PAREN, KV_NULL);
                add(s, name, TOKEN_RIGHT_PAREN, KV_NULL);
            }
        } else if (array) {
            add(s, name, TOKEN_LEFT_BRACKET, KV_NULL);
            add(s, name, TOKEN_NUMBER, kv_int(index));
            add(s, name, TOKEN_RIGHT_BRACKET, KV_NULL);
        } else {
            add(s, name, TOKEN_DOT, KV_NULL);
            copy(s, key);
        }
        if (fallback) {
            add(s, name, TOKEN_COALESCE, KV_NULL);
            add(s, name, TOKEN_LEFT_PAREN, KV_NULL);
            expand_names(s, after + 1, end, FRAME_OTHER);
            add(s, name, TOKEN_RIGHT_PAREN, KV_NULL);
        }
        add(s, name, TOKEN_SEMICOLON, KV_NULL);
        i = end + 1;
    }
}

typedef struct {
    FrameKind kind;
    bool      optional;   // en esta cadena ya hubo un ?.
    int       declaring;  // en un var/let/const (cuál): sus comas empiezan otra variable
} Frame;

static void expand_names(Sugar* s, uint32_t from, uint32_t to, FrameKind outer) {
    uint32_t capacity = 32, depth = 0;
    Frame* frames = malloc(capacity * sizeof *frames);
    Pattern* patterns = NULL;
    uint32_t pattern_count = 0, pattern_capacity = 0;
    if (!frames) return;
    frames[0] = (Frame){ outer, false, 0 };

    for (uint32_t i = from; i < to; i++) {
        int kind = kind_at(s, i);
        int before = i > from ? kind_at(s, i - 1) : 0;
        int next = kind_at(s, i + 1);
        Frame* frame = &frames[depth];

        if (kind == TOKEN_OPTIONAL_DOT) {
            frame->optional = true;
            // true: era ?. (a[i]?.b da null si i está fuera del arreglo).
            if (next == TOKEN_IDENTIFIER) add(s, i, TOKEN_DOT, KV_TRUE);
            else if (next != TOKEN_LEFT_PAREN && next != TOKEN_LEFT_BRACKET) copy(s, i);   // error de sintaxis
            continue;
        }

        if (kind == TOKEN_IDENTIFIER) {
            if (switch_brace(s, i) != NO_MATCH) {
                add(s, i, TOKEN_SWITCH, KV_NULL);
                continue;
            }
            if (frame->kind == FRAME_SWITCH && before_label(before) && is_word(s, i, "case")) {
                add(s, i, TOKEN_CASE, KV_NULL);
                continue;
            }
            int word = is_try(s, i) ? TOKEN_TRY : is_catch(s, i) ? TOKEN_CATCH : is_throw(s, i) ? TOKEN_THROW : 0;
            if (word) {
                add(s, i, word, KV_NULL);
                continue;
            }
        }

        // var {..} = v;  var [..] = v;
        bool declares = kind == TOKEN_VAR || kind == TOKEN_LET || kind == TOKEN_CONST;
        if (declares && (next == TOKEN_LEFT_BRACE || next == TOKEN_LEFT_BRACKET)) {
            uint32_t close = s->match[i + 1];
            uint32_t end = close != NO_MATCH && kind_at(s, close + 1) == TOKEN_ASSIGN
                         ? statement_end(s, close + 2, to) : NO_MATCH;
            if (end != NO_MATCH) {
                if (pattern_count == pattern_capacity) {
                    uint32_t grown_capacity = pattern_capacity ? pattern_capacity * 2 : 8;
                    Pattern* grown = realloc(patterns, grown_capacity * sizeof *grown);
                    if (!grown) break;
                    patterns = grown;
                    pattern_capacity = grown_capacity;
                }
                patterns[pattern_count++] = (Pattern){ i, i + 1, end };
                char hidden[48];
                hidden_name(s, i, hidden, sizeof hidden);
                add(s, i, TOKEN_VAR, KV_NULL);
                add_name(s, i, hidden);
                i = close;   // sigue en el =
                continue;
            }
        }

        // var a = 1, b = 2;  ->  var a = 1; var b = 2;  No en el for (sus
        // partes van entre ;) ni como cuerpo de un if sin llaves (solo la
        // primera sería del if).
        if (declares) {
            bool alone = before != TOKEN_LEFT_PAREN && before != TOKEN_RIGHT_PAREN && before != TOKEN_ELSE;
            frame->declaring = alone ? kind : 0;
        } else if (kind == TOKEN_SEMICOLON) {
            frame->declaring = 0;
        } else if (kind == TOKEN_COMMA && frame->declaring && next == TOKEN_IDENTIFIER) {
            add(s, i, TOKEN_SEMICOLON, KV_NULL);
            add(s, i, frame->declaring, KV_NULL);
            frame->optional = false;
            continue;
        }

        if (opens(kind)) {
            bool chained = (kind == TOKEN_LEFT_PAREN || kind == TOKEN_LEFT_BRACKET) && frame->optional &&
                           (before == TOKEN_IDENTIFIER || before == TOKEN_OPTIONAL_DOT ||
                            before == TOKEN_RIGHT_PAREN || before == TOKEN_RIGHT_BRACKET);
            // true: el ?. estaba justo delante (f?.(x)).
            if (chained) add(s, i, TOKEN_OPTIONAL_DOT, before == TOKEN_OPTIONAL_DOT ? KV_TRUE : KV_FALSE);
            else frame->optional = false;
            // {[clave]: v}
            bool key = kind == TOKEN_LEFT_BRACKET && frame->kind == FRAME_OBJECT && s->match[i] != NO_MATCH &&
                       (before == TOKEN_LEFT_BRACE || before == TOKEN_COMMA) && kind_at(s, s->match[i] + 1) == TOKEN_COLON;
            if (key) add(s, i, TOKEN_KEY_OPEN, KV_NULL);
            else copy(s, i);
            if (depth + 1 == capacity) {
                Frame* grown = realloc(frames, capacity * 2 * sizeof *grown);
                if (!grown) break;
                frames = grown;
                capacity *= 2;
            }
            FrameKind inner = kind == TOKEN_LEFT_BRACE ? brace_kind(s, i, frames[depth].kind)
                            : kind == TOKEN_LEFT_PAREN ? paren_kind(s, i) : FRAME_OTHER;
            frames[++depth] = (Frame){ inner, false, 0 };
            continue;
        }
        if (closes(kind)) {
            if (depth > 0) depth--;
            copy(s, i);
            continue;
        }

        copy(s, i);
        if (kind == TOKEN_IDENTIFIER) {
            if (frame->optional && before != TOKEN_DOT && before != TOKEN_OPTIONAL_DOT) frame->optional = false;
            if (frame->kind == FRAME_OBJECT && (before == TOKEN_LEFT_BRACE || before == TOKEN_COMMA) &&
                (next == TOKEN_COMMA || next == TOKEN_RIGHT_BRACE)) {
                add(s, i, TOKEN_COLON, KV_NULL);
                copy(s, i);
            }
        } else if (kind != TOKEN_DOT) {
            frame->optional = false;
        }
        if (kind == TOKEN_SEMICOLON && pattern_count > 0 && patterns[pattern_count - 1].end == i)
            declare_fields(s, &patterns[--pattern_count]);
    }
    free(frames);
    free(patterns);
}

// ==================== SEGUNDA PASADA: LLAVES ====================

static void add_braces(Sugar* s, uint32_t from, uint32_t to);
static uint32_t statement(Sugar* s, uint32_t i, uint32_t to);

static bool is_control(const Sugar* s, uint32_t i) {
    int kind = kind_at(s, i);
    return (kind == TOKEN_IF || kind == TOKEN_WHILE || kind == TOKEN_FOR) &&
           kind_at(s, i + 1) == TOKEN_LEFT_PAREN && s->match[i + 1] != NO_MATCH;
}

// El cuerpo que empieza en i: tal cual si lleva llaves; si no, con ellas.
static uint32_t body(Sugar* s, uint32_t i, uint32_t to) {
    int kind = kind_at(s, i);
    if (i >= to || closes(kind) || kind == TOKEN_SEMICOLON) return i;   // falta: error de sintaxis
    if (kind == TOKEN_LEFT_BRACE) {
        uint32_t end = s->match[i] == NO_MATCH ? to : s->match[i] + 1;
        copy(s, i);
        add_braces(s, i + 1, end);
        return end;
    }
    if (s->nested >= MAX_NESTED_BODIES) return i;
    s->nested++;
    add(s, i, TOKEN_LEFT_BRACE, KV_NULL);
    uint32_t end = statement(s, i, to);
    add(s, end > i ? end - 1 : i, TOKEN_RIGHT_BRACE, KV_NULL);
    s->nested--;
    return end;
}

// if (...) cuerpo [else ...], while (...) cuerpo, for (...) cuerpo.
static uint32_t control(Sugar* s, uint32_t i, uint32_t to) {
    for (;;) {
        bool is_if = kind_at(s, i) == TOKEN_IF;
        uint32_t close = s->match[i + 1];
        copy(s, i);
        add_braces(s, i + 1, close + 1);
        i = body(s, close + 1, to);
        if (!is_if || i >= to || kind_at(s, i) != TOKEN_ELSE) return i;
        copy(s, i++);
        if (kind_at(s, i) == TOKEN_IF && is_control(s, i)) continue;   // else if
        return body(s, i, to);
    }
}

// Una sentencia sin llaves: un if/while/for o hasta su `;`.
static uint32_t statement(Sugar* s, uint32_t i, uint32_t to) {
    if (is_control(s, i)) return control(s, i, to);
    uint32_t brace = switch_brace(s, i);
    if (brace != NO_MATCH && s->match[brace] != NO_MATCH) {   // acaba en su }, sin ;
        uint32_t end = s->match[brace] + 1;
        copy(s, i);
        add_braces(s, i + 1, end);
        return end;
    }
    if (is_try(s, i)) {   // acaba en la } de su catch
        uint32_t end = s->match[i + 1] + 1, handler = catch_of(s, i);
        if (handler != NO_MATCH) {
            uint32_t open = handler + 1;
            if (kind_at(s, open) == TOKEN_LEFT_PAREN && s->match[open] != NO_MATCH) open = s->match[open] + 1;
            if (kind_at(s, open) == TOKEN_LEFT_BRACE && s->match[open] != NO_MATCH) end = s->match[open] + 1;
        }
        copy(s, i);
        add_braces(s, i + 1, end);
        return end;
    }
    while (i < to) {
        int kind = kind_at(s, i);
        if (closes(kind)) return i;
        if (opens(kind) && s->match[i] != NO_MATCH) {
            uint32_t end = s->match[i] + 1;
            copy(s, i);
            add_braces(s, i + 1, end);
            i = end;
            continue;
        }
        copy(s, i++);
        if (kind == TOKEN_SEMICOLON) return i;
    }
    return i;
}

static void add_braces(Sugar* s, uint32_t from, uint32_t to) {
    for (uint32_t i = from; i < to;) {
        // Con más niveles que MAX_NESTED_BODIES (código generado) se copia sin mirar.
        if (is_control(s, i) && s->nested < MAX_NESTED_BODIES) {
            s->nested++;
            i = control(s, i, to);
            s->nested--;
        } else {
            copy(s, i++);
        }
    }
}

// ==================== PALABRAS RESERVADAS COMO CAMPOS ====================

// El texto de una palabra reservada, o NULL. and, or y not lo traen en su
// token (son también &&, || y !, que no son palabras).
static const char* reserved_text(KValue token) {
    static const struct { int kind; const char* text; } words[] = {
        { TOKEN_IF, "if" }, { TOKEN_ELSE, "else" }, { TOKEN_WHILE, "while" }, { TOKEN_FOR, "for" },
        { TOKEN_RETURN, "return" }, { TOKEN_BREAK, "break" }, { TOKEN_CONTINUE, "continue" },
        { TOKEN_DEFAULT, "default" }, { TOKEN_NULL, "null" }, { TOKEN_TRUE, "true" }, { TOKEN_FALSE, "false" },
        { TOKEN_UNDEFINED, "undefined" }, { TOKEN_VAR, "var" }, { TOKEN_LET, "let" }, { TOKEN_CONST, "const" },
        { TOKEN_FUNCTION, "function" }, { TOKEN_CLASS, "class" }, { TOKEN_NEW, "new" }, { TOKEN_THIS, "this" },
        { TOKEN_IN, "in" }, { TOKEN_AWAIT, "await" },
    };
    int kind = token_kind(token);
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (words[i].kind == kind) return words[i].text;
    if ((kind == TOKEN_AND || kind == TOKEN_OR || kind == TOKEN_BANG) && token_text(token)[0]) return token_text(token);
    return NULL;
}

// {class: "x"}, o.class y o?.default: ahí la palabra solo puede ser un nombre.
static void name_fields(Sugar* s) {
    for (uint32_t i = 1; i < s->count; i++) {
        int before = kind_at(s, i - 1);
        bool member = before == TOKEN_DOT || before == TOKEN_OPTIONAL_DOT;
        bool key = (before == TOKEN_LEFT_BRACE || before == TOKEN_COMMA) && kind_at(s, i + 1) == TOKEN_COLON;
        if (!member && !key) continue;
        KValue token = dc_array_get(s->tokens, i);
        const char* text = reserved_text(token);
        if (!text) continue;
        // switch (v) { default: ... }: es la etiqueta.
        if (key && before == TOKEN_LEFT_BRACE && brace_kind(s, i - 1, FRAME_OTHER) == FRAME_SWITCH) continue;
        KValue value = dc_string_new(text);
        KValue name = token_like(token, TOKEN_IDENTIFIER, value);
        dc_array_set(s->tokens, i, name);
        dc_release(name);
        dc_release(value);
    }
}

// ==================== ENTRADA ====================

KValue sugar_expand(KValue tokens) {
    Sugar s;
    if (begin(&s, tokens)) {
        name_fields(&s);
        expand_names(&s, 0, s.count, FRAME_OTHER);
    }
    free(s.match);
    KValue named = s.out;
    if (begin(&s, named)) add_braces(&s, 0, s.count);
    free(s.match);
    dc_release(named);
    return s.out;
}
