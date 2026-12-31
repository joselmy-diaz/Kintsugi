// Funciones: sus parámetros, su cuerpo en un búfer aparte y el closure que las crea.
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Antes de parsear, piece_prescan recorre los tokens: la k-ésima `function` o
// flecha es la función k. Las exportadas (!# export), las que comparten nombre con
// una variable, las que se nombran en un evento de una etiqueta (onClick="f") y, en
// la shell, todas, se registran con su nombre; las demás no lo llevan en el bytecode
// y se cargan con LOAD_FN k. Cada cuerpo se compila en un búfer aparte
// (beginFunction, endFunction) y piece_link arma: tabla, código principal, cuerpos.

int functionIndex(Compiler* c, const char* name) {
    if (!name || !dc_is_dict(c->fn_index)) return -1;
    KValue v = dc_dict_get(c->fn_index, name);
    return kv_is_null(v) ? -1 : (int)kv_to_int64(v);
}

void functions_reset(Compiler* c) {
    // Lo de una función que quedó abierta (un error), con los búferes de fuera.
    for (int i = 0; i < PIECE_MAX_FUNCTIONS; i++) {
        OpenFunction* f = &c->open[i];
        if (i < c->depth) {
            dc_release(f->locals);
            dc_release(f->captures);
            dc_release(f->boxed);
            dc_release(f->outside.buffer_obj);
            if (f->outside.has_constants) dc_release(f->outside.constants);
        }
        *f = (OpenFunction){ .locals = KV_NULL, .tree = KV_NULL, .captures = KV_NULL, .boxed = KV_NULL,
                             .outside = { .buffer_obj = KV_NULL, .constants = KV_NULL } };
    }
    c->depth = 0;
    for (uint32_t k = 0; k < c->fn_cap; k++) {
        dc_release(c->fns[k].body);
        dc_release(c->fns[k].name);
        dc_release(c->fns[k].dname);
        dc_release(c->fns[k].locals);
    }
    free(c->fns);
    c->fns = NULL;
    c->fn_next = c->fn_cap = 0;
}

// Los parámetros, en el árbol de la función (el que da functionTree: nombre,
// parámetros, posiciones). Parámetros desestructurados, como en React: function F({titulo, children}).
// El parámetro real es oculto ($props0, $props1...); al empezar el cuerpo
// cada campo se declara como variable local, con su valor por defecto si
// el campo falta o vale null.
static void setParams(Compiler* c, KValue fn, KValue params) {
    KValue names = dc_array_new(dc_array_len(params));
    KValue patterns = dc_array_new(0);
    for (uint32_t i = 0; i < dc_array_len(params); i++) {
        KValue param = dc_array_get(params, i);
        if (dc_is_dict(param) && dc_dict_has(param, "rest")) {   // ...b
            if (i + 1 < dc_array_len(params)) piece_error(c, "...name has to be the last parameter");
            dc_array_push(names, dc_dict_get(param, "name"));
            dc_dict_put(fn, "rest", KV_TRUE);
            continue;
        }
        if (dc_is_dict(param)) {   // b = 2
            KValue name = dc_dict_get(param, "name");
            dc_array_push(names, name);
            KValue pattern = dc_tree_new();
            dc_dict_put(pattern, "value", param);
            dc_array_push(patterns, pattern);
            dc_release(pattern);
            continue;
        }
        if (!dc_is_array(param)) {
            dc_array_push(names, param);
            continue;
        }
        char hidden[32];
        snprintf(hidden, sizeof hidden, "$props%u", i);
        KValue name = dc_string_new(hidden);
        dc_array_push(names, name);
        KValue pattern = dc_tree_new();
        dc_dict_put(pattern, "param", name);
        dc_dict_put(pattern, "fields", param);
        dc_array_push(patterns, pattern);
        dc_release(pattern);
        dc_release(name);
    }
    dc_dict_put(fn, "params", names);
    dc_dict_put(fn, "patterns", patterns);
    dc_release(names);
    dc_release(patterns);
}

// if (nombre == null) nombre = <por defecto>;
static void emitDefault(Compiler* c, KValue name, KValue value) {
    if (kv_is_null(value)) return;
    KValue local = dc_array_new(1);
    dc_array_push(local, name);
    emitLoadPath(c, local);
    dc_release(local);
    emitPushNull(c->bc);
    emitOp(c->bc, OP_EQ);
    size_t skip = emitForwardJump(c, OP_JZ);
    emitPushValue(c->bc, value);
    storeName(c, dc_string_chars(name));
    patchJump(c->bc, skip);
}

static void emitPatterns(Compiler* c, KValue patterns) {
    for (uint32_t p = 0; dc_is_array(patterns) && p < dc_array_len(patterns); p++) {
        KValue pattern = dc_array_get(patterns, p);
        KValue value = dc_dict_get(pattern, "value");
        if (dc_is_dict(value)) {
            emitDefault(c, dc_dict_get(value, "name"), dc_dict_get(value, "default"));
            continue;
        }
        KValue param = dc_dict_get(pattern, "param");
        KValue fields = dc_dict_get(pattern, "fields");
        for (uint32_t f = 0; f < dc_array_len(fields); f++) {
            KValue field = dc_array_get(fields, f);
            KValue name = dc_dict_get(field, "name");
            const char* text = dc_string_chars(name);
            // var campo = $propsN.campo;
            KValue path = dc_array_new(2);
            dc_array_push(path, param);
            dc_array_push(path, name);
            emitLoadPath(c, path);
            dc_release(path);
            declareName(c, text);
            if (dc_dict_has(field, "default")) emitDefault(c, name, dc_dict_get(field, "default"));
        }
    }
}

// Árbol de una función que se crea como valor en el código de fuera:
// "expr" (flecha o anónima) o "nested" (function g dentro de otra).
KValue functionTree(const char* kind) {
    KValue fn = dc_tree_new();
    KValue k = dc_string_new(kind);
    dc_dict_put(fn, "kind", k);
    dc_release(k);
    return fn;
}

static bool piece_open_box(const char* name, KValue value, void* ud) {
    (void)value;
    Compiler* c = ud;
    int idx = localIndex(c, name);
    if (idx >= 0) emitLocalOp(c, OP_LOAD_LOCAL, idx);
    else {
        idx = declareLocal(c, name);
        emitPushNull(c->bc);
    }
    emitNewBox(c, idx);
    noteBoxed(c, c->depth - 1, name);
    return true;
}

// function nombre(...). Dentro de otra es un closure que se guarda en la local
// `nombre` de la de fuera (declarada ya, para que el cuerpo la vea como propia).
KValue functionNamed(Compiler* c, KValue name) {
    bool nested = inFunction(c);
    KValue fn = nested ? functionTree("nested") : dc_tree_new();
    dc_dict_put(fn, "name", token_value(name));
    if (nested) declareLocal(c, token_text(name));
    return fn;
}

KValue paramTree(KValue name, const char* key, KValue value) {
    KValue param = dc_tree_new();
    dc_dict_put(param, "name", token_value(name));
    if (key) dc_dict_put(param, key, value);
    return param;
}

KValue beginFunction(Compiler* c, KValue fn, KValue params) {
    if (dc_is_array(params)) setParams(c, fn, params);
    dc_release(params);
    c->depth++;
    if (!inFunction(c)) {
        piece_error(c, "too many nested functions");
        return fn;
    }
    dc_dict_put(fn, "index", kv_int((int64_t)c->fn_next++));
    // El cuerpo va en su propio buffer (con sus propias referencias a operandos).
    BcStruct* bc = c->bc;
    c->open[c->depth - 1].outside = (PieceSaved){ bc->buffer_obj, bc->buffer, bc->constants, bc->has_constants, bc->block };
    bc->block = c->fn_next;   // función k (ya contada): bloque k + 1
    bc->buffer_obj = dc_buffer_new(256);
    bc->buffer = dc_buffer_ptr(bc->buffer_obj);
    bc->constants = KV_NULL;
    bc->has_constants = false;
    {
        // OP_ENTER n (n se conoce al cerrar); los parámetros son las primeras locales.
        int d = c->depth - 1;
        c->open[d].locals = dc_tree_new();
        c->open[d].local_count = 0;
        c->open[d].tree = fn;
        c->open[d].captures = dc_array_new(4);
        dc_release(c->consts[d + 1]);
        c->consts[d + 1] = KV_NULL;
        emitOp(c->bc, OP_ENTER);
        c->open[d].enter_pos = getCurrentOffset(c->bc);
        uint16_t zero = 0;
        dcb_write(c->bc->buffer, &zero, sizeof zero);
        if (dc_dict_has(fn, "rest")) emitOp(c->bc, OP_REST);
        KValue params = dc_dict_get(fn, "params");
        for (uint32_t i = 0; dc_is_array(params) && i < dc_array_len(params); i++)
            if (dc_is_string(dc_array_get(params, i))) declareLocal(c, dc_string_chars(dc_array_get(params, i)));
        // Las compartidas empiezan en su caja: los parámetros con su valor.
        uint32_t k = c->fn_next - 1;
        KValue shared = dc_is_array(c->shared) && k < dc_array_len(c->shared) ? dc_array_get(c->shared, k) : KV_NULL;
        if (dc_is_dict(shared)) dc_dict_foreach(shared, piece_open_box, c);
    }
    emitPatterns(c, dc_dict_get(fn, "patterns"));
    return fn;
}

typedef struct { KValue names, boxed; } LocalNames;

static bool piece_local_name(const char* name, KValue index, void* ud) {
    LocalNames* l = ud;
    char boxed[256];
    bool box = dc_is_dict(l->boxed) && dc_dict_has(l->boxed, name) && strlen(name) + 2 <= sizeof boxed;
    if (box) snprintf(boxed, sizeof boxed, "&%s", name);      // BcDebugFunction.locals
    KValue n = dc_string_new(box ? boxed : name);
    dc_array_set(l->names, kv_to_int64(index), n);
    dc_release(n);
    return true;
}

void endFunction(Compiler* c, KValue fn) {
    if (!inFunction(c)) {
        c->depth--;
        dc_release(fn);
        return;
    }
    BcStruct* bc = c->bc;
    int d = c->depth - 1;
    uint16_t n = (uint16_t)c->open[d].local_count;
    memcpy(bc->buffer->buffer + c->open[d].enter_pos, &n, sizeof n);
    // Las capturas: nombre y la local donde se copia al crear la función.
    KValue captures = c->open[d].captures;
    KValue capture_slots = dc_array_new(dc_array_len(captures));
    for (uint32_t i = 0; i < dc_array_len(captures); i++)
        dc_array_push(capture_slots, dc_dict_get(c->open[d].locals, dc_string_chars(dc_array_get(captures, i))));
    c->open[d].captures = KV_NULL;
    c->open[d].tree = KV_NULL;
    // Nombre de cada local por posición (para el depurador).
    KValue local_names = dc_array_new(c->open[d].local_count);
    for (uint32_t i = 0; i < c->open[d].local_count; i++) dc_array_push(local_names, KV_NULL);
    LocalNames names = { local_names, c->open[d].boxed };
    dc_dict_foreach(c->open[d].locals, piece_local_name, &names);
    dc_release(c->open[d].locals);
    c->open[d].locals = KV_NULL;
    dc_release(c->open[d].boxed);
    c->open[d].boxed = KV_NULL;
    // return implícito: una función sin return devuelve null
    if (!endsWith(c, c->after_return)) {
        emitPushNull(bc);
        emitReturn(bc);
    }

    uint32_t k = (uint32_t)kv_to_int64(dc_dict_get(fn, "index"));
    if (k >= c->fn_cap) {
        uint32_t cap = c->fn_cap ? c->fn_cap * 2 : 16;
        while (cap <= k) cap *= 2;
        PieceFn* grown = realloc(c->fns, cap * sizeof *grown);
        if (grown) {
            for (uint32_t i = c->fn_cap; i < cap; i++) grown[i] = (PieceFn){ KV_NULL, 0, KV_NULL, KV_NULL, KV_NULL };
            c->fns = grown;
            c->fn_cap = cap;
        }
    }
    KValue params = dc_dict_get(fn, "params");
    uint32_t count = dc_is_array(params) ? dc_array_len(params) : 0;
    KValue name = dc_dict_get(fn, "name");
    bool named = dc_is_string(name) && !kv_is_null(dc_dict_get(c->fn_named, dc_string_chars(name)));
    if (k < c->fn_cap) {
        c->fns[k].body = bc->buffer_obj;   // la referencia pasa a la tabla
        c->fns[k].params = count > 255 ? 255 : (uint8_t)count;
        c->fns[k].name = named ? dc_string_new(dc_string_chars(name)) : KV_NULL;
        dc_release(c->fns[k].dname);
        dc_release(c->fns[k].locals);
        c->fns[k].dname = dc_is_string(name) ? dc_string_new(dc_string_chars(name)) : KV_NULL;
        c->fns[k].locals = local_names;
        local_names = KV_NULL;
    } else {
        dc_release(bc->buffer_obj);
        piece_error(c, "out of memory");
    }
    dc_release(local_names);   // KV_NULL si ya es de la tabla
    if (bc->has_constants) dc_release(bc->constants);
    PieceSaved* saved = &c->open[d].outside;
    bc->buffer_obj = saved->buffer_obj;
    bc->buffer = saved->buffer;
    bc->constants = saved->constants;
    bc->has_constants = saved->has_constants;
    bc->block = saved->block;
    *saved = (PieceSaved){ KV_NULL, NULL, KV_NULL, false, 0 };
    c->depth--;
    // Una función como valor (flecha, anónima) o anidada: se crea aquí,
    // en el código de fuera. Con capturas es un closure (OP_CLOSURE con
    // los valores en el stack); sin ellas, la función de la tabla.
    KValue kind = dc_dict_get(fn, "kind");
    if (dc_is_string(kind)) {
        uint32_t ncap = dc_array_len(captures);
        if (ncap > 255) {
            piece_error(c, "a function captures too many variables (at most 255)");
            ncap = 255;
        }
        for (uint32_t i = 0; i < ncap; i++) {
            // Una compartida se captura con su caja, no con lo que vale.
            const char* captured = dc_string_chars(dc_array_get(captures, i));
            int slot = resolveName(c, captured);
            if (slot >= 0) {
                emitLocalOp(c, OP_LOAD_LOCAL, slot);
                continue;
            }
            KValue path = dc_array_new(1);
            dc_array_push(path, dc_array_get(captures, i));
            emitLoadPath(c, path);
            dc_release(path);
        }
        uint32_t index = c->function_base + k;
        if (index > 65535) piece_error(c, "too many functions (at most 65535)");
        if (ncap == 0) {
            emitLocalOp(c, OP_LOAD_FN, (int)index);
        } else {
            uint16_t idx16 = (uint16_t)index;
            uint8_t n8 = (uint8_t)ncap;
            emitOp(bc, OP_CLOSURE);
            dcb_write(bc->buffer, &idx16, sizeof idx16);
            dcb_write(bc->buffer, &n8, 1);
            for (uint32_t i = 0; i < ncap; i++) {
                uint16_t slot = (uint16_t)kv_to_int64(dc_array_get(capture_slots, i));
                dcb_write(bc->buffer, &slot, sizeof slot);
            }
        }
        // function g() {...} dentro de otra: la local g de la de fuera.
        if (strcmp(dc_string_chars(kind), "nested") == 0)
            storeName(c, dc_string_chars(dc_dict_get(fn, "name")));
    }
    dc_release(captures);
    dc_release(capture_slots);
    dc_release(fn);
}
