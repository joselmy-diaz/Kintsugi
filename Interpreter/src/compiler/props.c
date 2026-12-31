// Props que un componente del mismo programa no tiene.
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ------------------------------------------------------------------
// Props que el componente no tiene: de function Task({text, done}) se
// saben los nombres, así que <Task txt="x"/> es casi siempre una errata
// (se dibujaría sin el texto). Solo aviso.
// ------------------------------------------------------------------

// Los campos de `function NOMBRE({a, b = 1})` en i, o KV_NULL si no es así.
static KValue component_fields(KValue tokens, uint32_t i, uint32_t n) {
    static const int head[] = { TOKEN_FUNCTION, TOKEN_IDENTIFIER, TOKEN_LEFT_PAREN, TOKEN_LEFT_BRACE };
    for (uint32_t k = 0; k < 4; k++)
        if (i + k >= n || token_kind(dc_array_get(tokens, i + k)) != head[k]) return KV_NULL;
    KValue fields = dc_tree_new();
    int before = TOKEN_COMMA;
    uint32_t j = i + 4;
    for (; j < n; j++) {
        KValue t = dc_array_get(tokens, j);
        int kind = token_kind(t);
        if (kind == TOKEN_RIGHT_BRACE && before != TOKEN_LEFT_BRACE) break;
        if (kind == TOKEN_IDENTIFIER && before == TOKEN_COMMA) dc_dict_put(fields, token_text(t), KV_TRUE);
        before = kind;
    }
    if (j + 1 < n && token_kind(dc_array_get(tokens, j + 1)) == TOKEN_RIGHT_PAREN) return fields;
    dc_release(fields);
    return KV_NULL;
}

typedef struct { char text[256]; size_t len; } PieceNames;
static bool piece_join_name(const char* key, KValue value, void* ud) {
    (void)value;
    PieceNames* names = ud;
    int w = snprintf(names->text + names->len, sizeof names->text - names->len, "%s%s", names->len ? ", " : "", key);
    if (w > 0) names->len += (size_t)w;
    return names->len < sizeof names->text;
}

void check_props(KValue tokens, uint32_t n) {
    KValue components = dc_tree_new();   // nombre -> sus campos, o false si no se saben
    for (uint32_t i = 0; i + 1 < n; i++) {
        if (token_kind(dc_array_get(tokens, i)) != TOKEN_FUNCTION) continue;
        KValue id = dc_array_get(tokens, i + 1);
        if (token_kind(id) != TOKEN_IDENTIFIER) continue;
        KValue fields = component_fields(tokens, i, n);
        bool repeated = dc_dict_has(components, token_text(id));
        dc_dict_put(components, token_text(id), kv_is_null(fields) || repeated ? KV_FALSE : fields);
        dc_release(fields);
    }
    for (uint32_t i = 0; i < n; i++) {
        KValue tag = dc_array_get(tokens, i);
        if (token_kind(tag) != TOKEN_TAG_OPEN) continue;
        KValue fields = dc_dict_get(components, token_text(tag));
        if (!dc_is_dict(fields)) continue;
        int depth = 0;
        for (uint32_t j = i + 1; j < n; j++) {
            KValue t = dc_array_get(tokens, j);
            int kind = token_kind(t);
            if (kind == TOKEN_EXPR_OPEN) depth++;
            else if (kind == TOKEN_EXPR_CLOSE) depth--;
            if (depth > 0) continue;
            if (kind == TOKEN_TAG_END || kind == TOKEN_TAG_SELF_CLOSE) break;
            const char* name = kind == TOKEN_ATTR_NAME ? token_text(t) : NULL;
            if (!name || dc_dict_has(fields, name) || strcmp(name, "children") == 0 || strcmp(name, "key") == 0) continue;
            PieceGuess g = { name, NULL, strlen(name) <= 4 ? 2 : 3 };
            dc_dict_foreach(fields, piece_guess_visit, &g);
            PieceNames names = { "", 0 };
            dc_dict_foreach(fields, piece_join_name, &names);
            const char* shown = shownName(token_text(tag));
            if (g.best)
                token_report(t, TOKEN_REPORT_WARNING, "<%s> has no prop '%s': did you mean '%s'?\n", shown, name, g.best);
            else
                token_report(t, TOKEN_REPORT_WARNING, "<%s> has no prop '%s', so it is ignored (it takes: %s)\n",
                             shown, name, names.len ? names.text : "none");
        }
    }
    dc_release(components);
}
