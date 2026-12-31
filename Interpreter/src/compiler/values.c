// Valores: rutas, asignaciones, literales y variables escondidas.
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Temporary emitStoreTemporary(Compiler* c) {
    Temporary t;
    snprintf(t.name, sizeof t.name, "$t%u", c->temporaries++);
    declareName(c, t.name);
    return t;
}

void emitLoadName(Compiler* c, const char* name) {
    KValue path = dc_array_new(1);
    KValue text = dc_string_new(name);
    dc_array_push(path, text);
    emitLoadPath(c, path);
    dc_release(text);
    dc_release(path);
}

// Carga una ruta (a.b.c). La ruta [true] sola es el valor que ya está en
// la cima del stack (resultado de un índice): no hay nada que emitir.
void emitLoadPath(Compiler* c, KValue path) {
    uint32_t n = dc_array_len(path);
    if (n == 1 && kv_is_true(dc_array_get(path, 0))) return;
    KValue first = n ? dc_array_get(path, 0) : KV_NULL;
    const char* name = dc_is_string(first) ? dc_string_chars(first) : NULL;
    int idx = resolveName(c, name);
    int fn = idx == -1 ? functionIndex(c, name) : -1;
    if (idx == -1 && fn < 0) {
        noteUse(c, name);
        emitOpValue(c->bc, OP_LOAD_VAR, path);
        return;
    }
    // Una local, la propia función o una función sin nombre (por su índice).
    if (idx >= 0) {
        emitLocalOp(c, OP_LOAD_LOCAL, idx);
        if (isBoxed(c, c->depth - 1, name)) {
            emitPushValue(c->bc, kv_int(0));
            emitOp(c->bc, OP_GET_INDEX_OR_NULL);
        }
    }
    else if (idx == PIECE_CALLEE) emitOp(c->bc, OP_LOAD_CALLEE);
    else emitLocalOp(c, OP_LOAD_FN, (int)(c->function_base + (uint32_t)fn));
    if (n == 1) return;
    // local.campo...: el resto de la ruta parte del valor en el stack.
    KValue rest = dc_array_new(n);
    dc_array_push(rest, KV_TRUE);
    for (uint32_t i = 1; i < n; i++) dc_array_push(rest, dc_array_get(path, i));
    emitOpValue(c->bc, OP_LOAD_VAR, rest);
    dc_release(rest);
}

// El último a[i] como valor: dónde está su GET_INDEX y dónde acaba el
// valor (más allá en a?.[i], que sigue con la rama del null).
static void rememberIndex(Compiler* c, size_t at) {
    c->last_index.block = c->bc->block;
    c->last_index.at = at;
    c->last_index.end = c->bc->buffer->head;
}

// Lo recién compilado va delante de ?? o ?.: si es a[i], fuera del
// arreglo da null en lugar de un error.
void indexOrNull(Compiler* c) {
    DcBuffer* buf = c->bc->buffer;
    if (c->last_index.end > 0 && c->last_index.end == buf->head &&
        c->last_index.block == c->bc->block &&
        (uint8_t)buf->buffer[c->last_index.at] == OP_GET_INDEX)
        buf->buffer[c->last_index.at] = OP_GET_INDEX_OR_NULL;
}

// Asignación a una ruta (x = v, o.a.b = v, a[i] = v). Se prepara al ver el
// `=`, antes de compilar el valor. Devuelve el nombre (string) si es una
// variable simple; si no, deja en el stack contenedor y clave, y devuelve
// true para que al final se emita SET_ITEM.
KValue prepareAssign(Compiler* c, KValue path) {
    uint32_t n = dc_array_len(path);
    bool from_stack = n > 0 && kv_is_true(dc_array_get(path, 0));
    KValue target = KV_TRUE;
    if (n == 1 && !from_stack) {
        target = dc_array_get(path, 0);
        dc_retain(target);
    } else if (n == 1) {
        // a[i]: el GET_INDEX recién emitido sobra; el arreglo y el índice
        // ya están en el stack.
        DcBuffer* buf = c->bc->buffer;
        if (buf->head == c->get_index_end && buf->head > 0 &&
            buf->buffer[buf->head - 1] == OP_GET_INDEX) {
            buf->head--;
        }
    } else {
        KValue base = dc_array_new(n - 1);
        for (uint32_t i = 0; i + 1 < n; i++) dc_array_push(base, dc_array_get(path, i));
        emitLoadPath(c, base);   // [true] solo: el contenedor ya está en el stack
        dc_release(base);
        emitPushValue(c->bc, dc_array_get(path, n - 1));
    }
    dc_release(path);
    return target;
}

void finishAssign(Compiler* c, KValue target) {
    if (dc_is_string(target)) {
        checkAssign(c, dc_string_chars(target));
        storeName(c, dc_string_chars(target));
    }
    else emitOp(c->bc, OP_SET_ITEM);
    dc_release(target);
}

// x += v (y -=, *=, /=, %=): se prepara como una asignación y se carga el
// valor actual. Con a[i] u o.k, contenedor y clave ya están en el stack:
// DUP2 + GET_INDEX los lee sin volver a evaluar el índice. Devuelve
// [destino, opcode] para compoundFinish.
KValue compoundPrepare(Compiler* c, KValue path, uint8_t op) {
    KValue simple = KV_NULL;
    if (dc_array_len(path) == 1 && !kv_is_true(dc_array_get(path, 0))) {
        simple = dc_array_new(1);
        dc_array_push(simple, dc_array_get(path, 0));
    }
    KValue target = prepareAssign(c, path);
    if (!kv_is_null(simple)) {
        emitLoadPath(c, simple);
        dc_release(simple);
    } else {
        emitOp(c->bc, OP_DUP2);
        emitGetIndex(c->bc);
    }
    KValue pair = dc_array_new(2);
    dc_array_push(pair, target);
    dc_release(target);
    KValue code = kv_int(op);
    dc_array_push(pair, code);
    return pair;
}

void compoundFinish(Compiler* c, KValue pair) {
    KValue target = dc_array_get(pair, 0);
    dc_retain(target);
    emitOp(c->bc, (uint8_t)kv_to_int64(dc_array_get(pair, 1)));
    dc_release(pair);
    finishAssign(c, target);
}

// Lo que lleva armado un literal: cuántos valores hay sueltos en la pila
// y si debajo ya está el arreglo (u objeto) con los anteriores.
#define LITERAL_STARTED ((size_t)1 << 32)
static size_t literalLoose(size_t state) { return state & (LITERAL_STARTED - 1); }

// Los sueltos pasan al arreglo (que se crea si no lo había).
size_t arrayFlush(Compiler* c, size_t state) {
    size_t loose = literalLoose(state);
    if (state & LITERAL_STARTED) {
        if (loose == 0) return state;
        emitMakeArray(c->bc, (uint8_t)loose);
        emitOp(c->bc, OP_ADD);
    } else {
        emitMakeArray(c->bc, (uint8_t)loose);
    }
    return LITERAL_STARTED;
}

size_t arrayElement(Compiler* c, size_t state) {
    state++;
    return literalLoose(state) == 255 ? arrayFlush(c, state) : state;
}

void arrayFinish(Compiler* c, size_t state) { (void)arrayFlush(c, state); }
// ...x: lo que se pueda recorrer con for (un arreglo, un texto...).
void emitArraySpread(Compiler* c) {
    emitOp(c->bc, OP_ITER);
    emitOp(c->bc, OP_ADD);
}

// [objeto][otro] -> [objeto], con los campos del otro (si no es null):
//   for (k in otro) objeto[k] = otro[k];
void emitMergeFields(Compiler* c) {
    Temporary source = emitStoreTemporary(c);
    Temporary target = emitStoreTemporary(c);
    char key[32];
    snprintf(key, sizeof key, "%s_key", target.name);
    emitLoadName(c, source.name);
    size_t skip = emitForwardJump(c, OP_JZ);
    emitLoadName(c, source.name);
    emitOp(c->bc, OP_ITER);
    emitPushValue(c->bc, kv_int(0));
    size_t step = getCurrentOffset(c->bc);
    size_t exit = emitForName(c, key);
    emitLoadName(c, target.name);
    emitLoadName(c, key);
    emitLoadName(c, source.name);
    emitLoadName(c, key);
    emitGetIndex(c->bc);
    emitOp(c->bc, OP_SET_ITEM);
    emitJumpBack(c, step);
    patchJump(c->bc, exit);
    emitPop(c->bc);
    emitPop(c->bc);
    patchJump(c->bc, skip);
    emitLoadName(c, target.name);
}

// MAKE_OBJECT lleva la cuenta en un byte: más de 255 campos es un error
// (antes se cortaba a 8 bits y se perdían campos sin avisar).
void emitObjectLiteral(Compiler* c, size_t state) {
    size_t n = literalLoose(state);
    bool started = (state & LITERAL_STARTED) != 0;
    if (started && n == 0) return;
    if (n > 255) piece_error(c, "too many fields in an object literal (at most 255)");
    emitMakeObject(c->bc, (uint8_t)(n > 255 ? 255 : n));
    if (started) emitMergeFields(c);
}

size_t objectSpreadOpen(Compiler* c, size_t state) {
    emitObjectLiteral(c, state);
    return LITERAL_STARTED;
}

KValue listWith(KValue list, KValue item) {
    if (kv_is_null(list)) list = dc_array_new(4);
    dc_array_push(list, item);
    return list;
}

// Ruta ["a", "b"] a partir de "a.b".
KValue dottedPath(const char* name) {
    KValue path = dc_array_new(2);
    const char* start = name;
    for (const char* p = name;; p++) {
        if (*p == '.' || *p == '\0') {
            KValue part = dc_string_new_len(start, (size_t)(p - start));
            dc_array_push(path, part);
            dc_release(part);
            if (*p == '\0') break;
            start = p + 1;
        }
    }
    return path;
}

void emitPushText(Compiler* c, const char* text) {
    KValue value = dc_string_new(text);
    emitPushValue(c->bc, value);
    dc_release(value);
}

// a[i]?.b: Sugar.c marca el punto, y fuera del arreglo da null.
KValue memberOf(Compiler* c, KValue path, KValue dot, KValue name) {
    if (kv_is_true(token_value(dot))) indexOrNull(c);
    return listWith(path, token_value(name));
}

void emitIndex(Compiler* c) {
    emitGetIndex(c->bc);
    c->get_index_end = c->bc->buffer->head;
    rememberIndex(c, c->get_index_end - 1);
}

void emitOptionalIndex(Compiler* c, size_t skip) {
    size_t at = c->bc->buffer->head;
    emitGetIndex(c->bc);
    emitNullResult(c, skip);
    rememberIndex(c, at);
}

void emitStep(Compiler* c, KValue path, uint8_t op) {
    KValue target = compoundPrepare(c, path, op);
    emitPushValue(c->bc, kv_int(1));
    compoundFinish(c, target);
}

void emitHasKey(Compiler* c) {
    Temporary where = emitStoreTemporary(c);
    Temporary what = emitStoreTemporary(c);
    emitLoadName(c, where.name);
    emitLoadName(c, what.name);
    emitHiddenMethod(c, "$has", 1);
}
