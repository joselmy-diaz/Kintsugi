// Lo que hace falta saber de los tokens antes de compilar: qué exporta el
// programa, dónde están las flechas, qué función es la k-ésima y qué variables
// cambia una función de dentro.
#include "compiler.h"
#include "Modules.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Nombres de "!# export a, b".
static void prescanExports(Compiler* c, const char* text, KValue exported) {
    while (*text == ' ' || *text == '\t') text++;
    if (text[0] == '!' && text[1] == '#') text += 2;
    while (*text == ' ' || *text == '\t') text++;
    const size_t w = sizeof "export" - 1;
    if (strncmp(text, "export", w) != 0 || (text[w] && text[w] != ' ' && text[w] != '\t')) return;
    const char* p = text + w;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        const char* start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ',' && *p != '\n' && *p != '\r') p++;
        if (p > start && (p - start) < 128) {
            char name[128];
            memcpy(name, start, (size_t)(p - start));
            name[p - start] = '\0';
            if (strncmp(name, "//", 2) == 0) break;
            if (kv_is_null(dc_dict_get(exported, name))) {
                dc_dict_put(exported, name, KV_TRUE);
                KValue s = dc_string_new(name);
                dc_array_push(c->exports, s);
                dc_release(s);
            }
        }
        if (*p == '\n' || *p == '\r') break;
    }
}

// Las flechas se reconocen mirando hacia atrás desde "=>": el "(" que abre
// sus parámetros pasa a ARROW_OPEN (si no, la gramática no sabría si
// "(a, b)" es una expresión), un parámetro solo a ARROW_PARAM, y un "{"
// justo después a ARROW_BODY (un bloque, no un objeto).
static void markToken(KValue tokens, uint32_t i, int kind) {
    KValue old = dc_array_get(tokens, i);
    KValue t = token_new(kind, token_value(old));
    dc_array_set(tokens, i, t);
    dc_release(t);
}

static void piece_mark_arrows(KValue tokens) {
    uint32_t n = dc_is_array(tokens) ? dc_array_len(tokens) : 0;
    for (uint32_t i = 0; i < n; i++) {
        if (token_kind(dc_array_get(tokens, i)) != TOKEN_ARROW || i == 0) continue;
        int prev = token_kind(dc_array_get(tokens, i - 1));
        if (prev == TOKEN_IDENTIFIER) {
            markToken(tokens, i - 1, TOKEN_ARROW_PARAM);
        } else if (prev == TOKEN_RIGHT_PAREN) {
            int depth = 0;
            for (int64_t j = (int64_t)i - 1; j >= 0; j--) {
                int kind = token_kind(dc_array_get(tokens, j));
                if (kind == TOKEN_RIGHT_PAREN) depth++;
                else if (kind == TOKEN_LEFT_PAREN && --depth == 0) {
                    markToken(tokens, (uint32_t)j, TOKEN_ARROW_OPEN);
                    break;
                }
            }
        }
        if (i + 1 < n && token_kind(dc_array_get(tokens, i + 1)) == TOKEN_LEFT_BRACE)
            markToken(tokens, i + 1, TOKEN_ARROW_BODY);
    }
}

// ¿Empieza aquí una función (en el orden en que la gramática las abre)?
// function NOMBRE, function ( (anónima) y cada "=>".
static bool startsFunction(KValue tokens, uint32_t i, uint32_t n) {
    int kind = token_kind(dc_array_get(tokens, i));
    if (kind == TOKEN_ARROW) return true;
    if (kind != TOKEN_FUNCTION || i + 1 >= n) return false;
    int next = token_kind(dc_array_get(tokens, i + 1));
    return next == TOKEN_IDENTIFIER || next == TOKEN_LEFT_PAREN;
}

// ------------------------------------------------------------------
// Qué variables cambia una función de dentro (c->shared). Se miran los
// tokens: qué declara cada función y qué nombres asigna; una asignación es
// de la función más cercana, hacia fuera, que declara el nombre.
// ------------------------------------------------------------------
typedef struct { int parent; uint32_t end; KValue declared; KValue shared; } SharedScope;

static bool scanOpens(int kind) {
    return kind == TOKEN_LEFT_PAREN || kind == TOKEN_ARROW_OPEN || kind == TOKEN_LEFT_BRACKET ||
           kind == TOKEN_LEFT_BRACE || kind == TOKEN_ARROW_BODY || kind == TOKEN_EXPR_OPEN ||
           kind == TOKEN_KEY_OPEN;
}

static bool scanCloses(int kind) {
    return kind == TOKEN_RIGHT_PAREN || kind == TOKEN_RIGHT_BRACKET || kind == TOKEN_RIGHT_BRACE ||
           kind == TOKEN_EXPR_CLOSE;
}

static int scanKind(KValue tokens, uint32_t i) {
    return i < dc_array_len(tokens) ? token_kind(dc_array_get(tokens, i)) : 0;
}

static const char* scanText(KValue tokens, uint32_t i) { return token_text(dc_array_get(tokens, i)); }

// El último token de la función que empieza en i (`function` o =>).
static uint32_t functionEnd(KValue tokens, uint32_t i, uint32_t n, const uint32_t* match) {
    if (scanKind(tokens, i) == TOKEN_FUNCTION) {
        uint32_t open = i + 1 + (scanKind(tokens, i + 1) == TOKEN_IDENTIFIER);
        uint32_t body = open < n && match[open] < n ? match[open] + 1 : n;
        return body < n && match[body] < n ? match[body] : n;
    }
    if (scanKind(tokens, i + 1) == TOKEN_ARROW_BODY) return match[i + 1];
    int choices = 0;   // x => a ? b : c, y no el : de fuera
    for (uint32_t k = i + 1; k < n; k++) {
        int kind = scanKind(tokens, k);
        if (scanOpens(kind)) {
            if (match[k] >= n) return n;
            k = match[k];
        } else if (scanCloses(kind) || kind == TOKEN_COMMA || kind == TOKEN_SEMICOLON) return k - 1;
        else if (kind == TOKEN_QUESTION) choices++;
        else if (kind == TOKEN_COLON && choices-- == 0) return k - 1;
    }
    return n;
}

static bool isAssignOp(int kind) {
    return kind == TOKEN_ASSIGN || kind == TOKEN_PLUS_ASSIGN || kind == TOKEN_MINUS_ASSIGN ||
           kind == TOKEN_STAR_ASSIGN || kind == TOKEN_SLASH_ASSIGN || kind == TOKEN_PERCENT_ASSIGN ||
           kind == TOKEN_PLUS_PLUS || kind == TOKEN_MINUS_MINUS;
}

static void scan_shared(Compiler* c, KValue tokens, uint32_t n) {
    c->shared = dc_array_new(16);
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; i++) count += startsFunction(tokens, i, n);
    if (count < 2) return;   // sin una función dentro de otra no hay nada que compartir
    uint32_t* match = malloc(n * sizeof *match);
    uint32_t* open = malloc(n * sizeof *open);
    SharedScope* scopes = calloc(count, sizeof *scopes);
    KValue sets = dc_array_new(16);   // [función, nombre, función, nombre...]
    if (!match || !open || !scopes) goto done;
    for (uint32_t i = 0, depth = 0; i < n; i++) {
        match[i] = n;
        int kind = scanKind(tokens, i);
        if (scanOpens(kind)) open[depth++] = i;
        else if (scanCloses(kind) && depth > 0) {
            match[open[--depth]] = i;
            match[i] = open[depth];
        }
    }
    int now = -1, next = 0;
    for (uint32_t i = 0; i < n; i++) {
        while (now >= 0 && i > scopes[now].end) now = scopes[now].parent;
        int kind = scanKind(tokens, i), after = scanKind(tokens, i + 1);
        int before = i > 0 ? scanKind(tokens, i - 1) : 0;
        if (startsFunction(tokens, i, n)) {
            // El nombre de una función anidada es de la de fuera; no se comparte.
            if (now >= 0 && kind == TOKEN_FUNCTION && after == TOKEN_IDENTIFIER &&
                !dc_dict_has(scopes[now].declared, scanText(tokens, i + 1)))
                dc_dict_put(scopes[now].declared, scanText(tokens, i + 1), KV_FALSE);
            SharedScope* f = &scopes[next];
            *f = (SharedScope){ now, functionEnd(tokens, i, n, match), dc_tree_new(), dc_tree_new() };
            now = next++;
            uint32_t from = 0, to = 0;   // sus parámetros
            if (kind == TOKEN_FUNCTION) {
                from = i + 1 + (after == TOKEN_IDENTIFIER);
                to = from < n ? match[from] : n;
            } else if (before == TOKEN_ARROW_PARAM) {
                dc_dict_put(f->declared, scanText(tokens, i - 1), KV_TRUE);
            } else if (before == TOKEN_RIGHT_PAREN) {
                from = match[i - 1];
                to = i - 1;
            }
            for (uint32_t k = from; k < to && k < n; k++)
                if (scanKind(tokens, k) == TOKEN_IDENTIFIER) dc_dict_put(f->declared, scanText(tokens, k), KV_TRUE);
            continue;
        }
        if (now < 0) continue;
        KValue declared = scopes[now].declared;
        if ((kind == TOKEN_VAR || kind == TOKEN_LET || kind == TOKEN_CONST) && after == TOKEN_IDENTIFIER) {
            dc_dict_put(declared, scanText(tokens, i + 1), KV_TRUE);
        } else if (kind == TOKEN_CATCH && after == TOKEN_LEFT_PAREN && scanKind(tokens, i + 2) == TOKEN_IDENTIFIER) {
            dc_dict_put(declared, scanText(tokens, i + 2), KV_TRUE);
        } else if (kind == TOKEN_FOR) {   // for (x in ...), for (k, v in ...)
            uint32_t k = i + 1 + (after == TOKEN_LEFT_PAREN);
            int first = scanKind(tokens, k);
            k += first == TOKEN_VAR || first == TOKEN_LET || first == TOKEN_CONST;
            bool two = scanKind(tokens, k + 1) == TOKEN_COMMA && scanKind(tokens, k + 3) == TOKEN_IN;
            if (scanKind(tokens, k) == TOKEN_IDENTIFIER && (two || scanKind(tokens, k + 1) == TOKEN_IN))
                dc_dict_put(declared, scanText(tokens, k), KV_TRUE);
            if (two && scanKind(tokens, k + 2) == TOKEN_IDENTIFIER)
                dc_dict_put(declared, scanText(tokens, k + 2), KV_TRUE);
        } else if (kind == TOKEN_IDENTIFIER && before != TOKEN_DOT && isAssignOp(after)) {
            dc_array_push(sets, kv_int(now));
            dc_array_push(sets, token_value(dc_array_get(tokens, i)));
        }
    }
    for (uint32_t i = 0; i + 1 < dc_array_len(sets); i += 2) {
        int from = (int)kv_to_int64(dc_array_get(sets, i)), owner = from;
        const char* name = dc_string_chars(dc_array_get(sets, i + 1));
        while (owner >= 0 && !dc_dict_has(scopes[owner].declared, name)) owner = scopes[owner].parent;
        if (owner >= 0 && owner != from && kv_is_true(dc_dict_get(scopes[owner].declared, name)))
            dc_dict_put(scopes[owner].shared, name, KV_TRUE);
    }
    for (int k = 0; k < next; k++) dc_array_push(c->shared, scopes[k].shared);
done:
    for (uint32_t k = 0; scopes && k < count; k++) {
        if (!dc_is_dict(scopes[k].declared)) continue;
        dc_release(scopes[k].declared);
        dc_release(scopes[k].shared);
    }
    dc_release(sets);
    free(scopes);
    free(open);
    free(match);
}

void prescan_reset(Compiler* c) {
    KValue* own[] = { &c->fn_index, &c->fn_named, &c->exports, &c->shared };
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) {
        dc_release(*own[i]);
        *own[i] = KV_NULL;
    }
}

void piece_prescan(Compiler* c, KValue tokens) {
    bool all_named = c->all_named;
    check_props(tokens, dc_is_array(tokens) ? dc_array_len(tokens) : 0);
    piece_mark_arrows(tokens);
    scan_shared(c, tokens, dc_is_array(tokens) ? dc_array_len(tokens) : 0);
    c->fn_index = dc_table_new(32);
    c->fn_named = dc_table_new(16);
    c->exports = dc_array_new(4);
    KValue vars = dc_table_new(32);       // nombres que también son variables o manejadores
    KValue exported = dc_table_new(8);
    uint32_t n = dc_is_array(tokens) ? dc_array_len(tokens) : 0;
    for (uint32_t i = 0; i < n; i++) {
        KValue t = dc_array_get(tokens, i);
        int kind = token_kind(t);
        int next = i + 1 < n ? token_kind(dc_array_get(tokens, i + 1)) : 0;
        int prev = i > 0 ? token_kind(dc_array_get(tokens, i - 1)) : 0;
        if (kind == TOKEN_COMPILER_DIRECTIVE) {
            prescanExports(c, token_text(t), exported);
        } else if (kind == TOKEN_IDENTIFIER && prev == TOKEN_DOT && i >= 2 &&
                   modules_by_name(token_text(dc_array_get(tokens, i - 2)), token_text(t),
                                   next == TOKEN_LEFT_PAREN && i + 2 < n &&
                                       token_kind(dc_array_get(tokens, i + 2)) == TOKEN_STRING)) {
            // Un documento que abre el plugin nombra funciones del programa
            // (onClick="guardar", <Reloj/>) que el código no ve.
            all_named = true;
        } else if (kind == TOKEN_ATTR_NAME && strncmp(token_text(t), "on", 2) == 0 && next == TOKEN_STRING) {
            // onClick="guardar": el plugin busca la función por su nombre.
            const char* handler = token_text(dc_array_get(tokens, i + 1));
            char name[128];
            size_t len = strcspn(handler, " \t");
            if (len > 0 && len < sizeof name) {
                memcpy(name, handler, len);
                name[len] = '\0';
                dc_dict_put(vars, name, KV_TRUE);
            }
        } else if ((kind == TOKEN_VAR || kind == TOKEN_LET || kind == TOKEN_CONST) && next == TOKEN_IDENTIFIER) {
            dc_dict_put(vars, token_text(dc_array_get(tokens, i + 1)), KV_TRUE);
        } else if (kind == TOKEN_IDENTIFIER && prev != TOKEN_DOT &&
                   (next == TOKEN_ASSIGN || next == TOKEN_PLUS_ASSIGN || next == TOKEN_MINUS_ASSIGN ||
                    next == TOKEN_STAR_ASSIGN || next == TOKEN_SLASH_ASSIGN ||
                    next == TOKEN_PERCENT_ASSIGN || next == TOKEN_IN)) {
            dc_dict_put(vars, token_text(t), KV_TRUE);
        }
    }
    // Primero cuáles llevan nombre (una con nombre lo lleva en todas sus definiciones).
    for (uint32_t i = 0; i + 1 < n; i++) {
        if (token_kind(dc_array_get(tokens, i)) != TOKEN_FUNCTION) continue;
        KValue id = dc_array_get(tokens, i + 1);
        if (token_kind(id) != TOKEN_IDENTIFIER) continue;
        const char* name = token_text(id);
        if (all_named || !kv_is_null(dc_dict_get(vars, name)) || !kv_is_null(dc_dict_get(exported, name)))
            dc_dict_put(c->fn_named, name, KV_TRUE);
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!startsFunction(tokens, i, n)) continue;
        KValue id = i + 1 < n ? dc_array_get(tokens, i + 1) : KV_NULL;
        if (token_kind(dc_array_get(tokens, i)) != TOKEN_FUNCTION || token_kind(id) != TOKEN_IDENTIFIER) {
            k++;   // flecha o anónima: sin nombre, solo ocupa su índice
            continue;
        }
        const char* name = token_text(id);
        if (kv_is_null(dc_dict_get(c->fn_named, name)) && k <= 65535)
            dc_dict_put(c->fn_index, name, kv_int(k));   // si se repite, gana la última
        k++;
    }
    dc_release(vars);
    dc_release(exported);
}
