// Lo que se avisa de los nombres: los que no existen (al enlazar) y las const que
// se cambian.
#include "compiler.h"
#include "Modules.h"
#include "Parser.h"
#include "plugin_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ------------------------------------------------------------------
// Nombres que no existen: los globales que el programa lee y no declara
// se miran al enlazar; si tampoco están fuera (parserSetKnownGlobal),
// aviso con el sitio del primer uso y el nombre parecido. Solo aviso: el
// programa se compila igual (al ejecutar sigue el error de siempre).
// ------------------------------------------------------------------

void noteDef(Compiler* c, const char* name) {
    if (!c->known || !name) return;
    if (kv_is_null(c->defs)) c->defs = dc_tree_new();
    dc_dict_put(c->defs, name, KV_TRUE);
}

void noteUse(Compiler* c, const char* name) {
    if (!c->known || !name) return;
    if (kv_is_null(c->uses)) c->uses = dc_tree_new();
    if (dc_dict_has(c->uses, name)) return;
    KValue here = token_here();
    dc_dict_put(c->uses, name, kv_is_null(here) ? KV_TRUE : here);
}

// ------------------------------------------------------------------
// const: cambiarla es un error. En una función se sabe al momento; las
// globales se miran al enlazar (la función que la cambia puede ir antes
// que su const). Un nombre que también se declara con var o let en el
// mismo ámbito no cuenta: las variables son de la función, no del bloque.
// ------------------------------------------------------------------

// El nombre como se escribió: un módulo importado lo lleva en $N$nombre.
const char* shownName(const char* name) {
    if (name[0] != '$') return name;
    const char* end = strchr(name + 1, '$');
    return end ? end + 1 : name;
}

void noteConst(Compiler* c, const char* name, bool constant) {
    int d = inFunction(c) ? c->depth : 0;
    if (kv_is_null(c->consts[d])) c->consts[d] = dc_tree_new();
    // false: también es var o let; ya no vuelve a ser const.
    bool known = dc_dict_has(c->consts[d], name);
    if (constant && !known) dc_dict_put(c->consts[d], name, KV_TRUE);
    else if (!constant) dc_dict_put(c->consts[d], name, KV_FALSE);
}

static bool isConst(Compiler* c, int d, const char* name) {
    return dc_is_dict(c->consts[d]) && kv_is_true(dc_dict_get(c->consts[d], name));
}

static void constError(Compiler* c, KValue where, const char* name) {
    token_report(where, TOKEN_REPORT_ERROR,
                 "'%s' is a const: it cannot change (declare it with var or let)", shownName(name));
    c->failed = true;
}

bool isCaptured(Compiler* c, int depth, const char* name) {
    KValue names = c->open[depth - 1].captures;
    for (uint32_t i = 0; dc_is_array(names) && i < dc_array_len(names); i++)
        if (strcmp(dc_string_chars(dc_array_get(names, i)), name) == 0) return true;
    return false;
}

// Antes de `nombre = v` (no de var nombre = v).
void checkAssign(Compiler* c, const char* name) {
    for (int d = inFunction(c) ? c->depth : 0; d > 0; d--) {
        if (!dc_dict_has(c->open[d - 1].locals, name) || isCaptured(c, d, name)) continue;
        if (isConst(c, d, name)) constError(c, KV_NULL, name);
        else if (d < c->depth && !isBoxed(c, d - 1, name))
            token_report(KV_NULL, TOKEN_REPORT_WARNING,
                "'%s' belongs to the outer function: this changes a copy, and the next call starts from the old value\n"
                "   Keep it in an object: var state = {%s: ...}; state.%s = ...\n",
                shownName(name), shownName(name), shownName(name));
        return;
    }
    if (kv_is_null(c->global_sets)) c->global_sets = dc_tree_new();
    if (dc_dict_has(c->global_sets, name)) return;
    KValue here = token_here();
    dc_dict_put(c->global_sets, name, kv_is_null(here) ? KV_TRUE : here);
}

static bool piece_check_const(const char* name, KValue where, void* ud) {
    Compiler* c = ud;
    if (isConst(c, 0, name)) constError(c, kv_type(where) == TYPE_TOKEN ? where : KV_NULL, name);
    return true;
}

void names_reset(Compiler* c) {
    KValue* own[] = { &c->uses, &c->defs, &c->global_sets };
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) {
        dc_release(*own[i]);
        *own[i] = KV_NULL;
    }
    for (int i = 0; i <= PIECE_MAX_FUNCTIONS; i++) {
        dc_release(c->consts[i]);
        c->consts[i] = KV_NULL;
    }
}

// Distancia de edición (para "did you mean"), hasta 3; más, 99.
static int piece_distance(const char* a, const char* b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la > 32 || lb > 32 || (la > lb ? la - lb : lb - la) > 3) return 99;
    int row[33];
    for (size_t j = 0; j <= lb; j++) row[j] = (int)j;
    for (size_t i = 1; i <= la; i++) {
        int prev = row[0];
        row[0] = (int)i;
        for (size_t j = 1; j <= lb; j++) {
            int cur = row[j];
            int sub = prev + (a[i - 1] != b[j - 1]);
            int best = row[j] + 1 < row[j - 1] + 1 ? row[j] + 1 : row[j - 1] + 1;
            row[j] = sub < best ? sub : best;
            prev = cur;
        }
    }
    return row[lb];
}

bool piece_guess_visit(const char* key, KValue value, void* ud) {
    (void)value;
    PieceGuess* g = ud;
    int d = piece_distance(g->name, key);
    if (d < g->distance) { g->distance = d; g->best = key; }
    return true;
}

static bool piece_defined(Compiler* c, const char* name) {
    return (dc_is_dict(c->defs) && dc_dict_has(c->defs, name)) ||
           (dc_is_dict(c->fn_index) && dc_dict_has(c->fn_index, name)) ||
           (dc_is_dict(c->fn_named) && dc_dict_has(c->fn_named, name)) ||
           c->known(name);
}

static void piece_check_use(Compiler* c, const char* name, KValue where) {
    // Una letra de diferencia en los nombres cortos; dos en los demás.
    PieceGuess g = { name, NULL, strlen(name) <= 4 ? 2 : 3 };
    if (dc_is_dict(c->defs)) dc_dict_foreach(c->defs, piece_guess_visit, &g);
    if (dc_is_dict(c->fn_index)) dc_dict_foreach(c->fn_index, piece_guess_visit, &g);
    if (dc_is_dict(c->fn_named)) dc_dict_foreach(c->fn_named, piece_guess_visit, &g);
    // Lo de fuera (funciones globales, módulos) no se puede recorrer: se
    // prueban las variantes de una letra más comunes.
    static const char* const common[] = { "console", "math", "fs", "vm", "daemon", "open_file",
        "wait", "wait_for", "check", "result", "cancel", "now", "time", "date", "number", "type",
        "to_json", "from_json", "env", "args", "exit", "parallel", "ffi", NULL };
    for (int i = 0; common[i]; i++)
        if (c->known(common[i])) piece_guess_visit(common[i], KV_NULL, &g);
    for (size_t i = 0; i < plugin_info_count(); i++)   // los módulos de los plugins instalados
        if (c->known(plugin_info(i)->module)) piece_guess_visit(plugin_info(i)->module, KV_NULL, &g);
    KValue tok = kv_type(where) == TYPE_TOKEN ? where : KV_NULL;
    if (g.best)
        token_report(tok, TOKEN_REPORT_WARNING, "'%s' is not defined: did you mean '%s'?\n", shownName(name), shownName(g.best));
    else
        token_report(tok, TOKEN_REPORT_WARNING, "'%s' is not defined (no variable, function or module has that name)\n", shownName(name));
}

// Los avisos, en el orden del archivo (el árbol los da por nombre).
typedef struct { const char* name; KValue where; } PieceUse;
typedef struct { Compiler* c; PieceUse* items; size_t count, cap; } PieceUses;
static bool piece_collect_use(const char* name, KValue where, void* ud) {
    PieceUses* u = ud;
    if (piece_defined(u->c, name)) return true;
    if (u->count == u->cap) {
        size_t cap = u->cap ? u->cap * 2 : 8;
        PieceUse* more = realloc(u->items, cap * sizeof *more);
        if (!more) return false;
        u->items = more;
        u->cap = cap;
    }
    u->items[u->count++] = (PieceUse){ name, where };
    return true;
}

static int piece_use_cmp(const void* a, const void* b) {
    const PieceUse* x = a;
    const PieceUse* y = b;
    uint32_t lx = kv_type(x->where) == TYPE_TOKEN ? token_line(x->where) : 0;
    uint32_t ly = kv_type(y->where) == TYPE_TOKEN ? token_line(y->where) : 0;
    int fx = kv_type(x->where) == TYPE_TOKEN ? (int)token_file(x->where) : 0;
    int fy = kv_type(y->where) == TYPE_TOKEN ? (int)token_file(y->where) : 0;
    if (fx != fy) return fx < fy ? -1 : 1;
    return lx < ly ? -1 : lx > ly;
}

// Al enlazar: los nombres leídos que no existen y las const globales que se cambian.
void piece_check_names(Compiler* c) {
    if (c->known && dc_is_dict(c->uses) && !modules_is_shell()) {
        PieceUses u = { .c = c };
        dc_dict_foreach(c->uses, piece_collect_use, &u);
        if (u.count) qsort(u.items, u.count, sizeof *u.items, piece_use_cmp);
        for (size_t i = 0; i < u.count; i++) piece_check_use(c, u.items[i].name, u.items[i].where);
        free(u.items);
    }
    if (dc_is_dict(c->global_sets)) dc_dict_foreach(c->global_sets, piece_check_const, c);
}
