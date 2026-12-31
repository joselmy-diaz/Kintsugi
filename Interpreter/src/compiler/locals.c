// Las locales por posición de cada función, los closures que las capturan y las
// variables que comparten (en una caja).
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Locales por posición. Dentro de una función, cada parámetro, var/let/
// const, variable de for-in y campo de props tiene un índice (por orden de
// aparición) y se lee y guarda con LOAD_LOCAL/STORE_LOCAL. Un nombre se usa
// por posición desde su declaración; antes (y fuera de funciones) sigue
// yendo por nombre, como siempre: globales y root.

// Closures: una función dentro de otra ve las locales de las de fuera.
// Cada nombre de fuera que usa se copia en una local suya al crearla
// (captura por valor): OpenFunction.captures guarda esos nombres, en orden.

// Variables compartidas: las que cambia una función de dentro. No van en su
// local sino en una caja, un arreglo de un elemento: al capturarla se copia
// la caja, y las dos funciones ven la misma variable. Cuáles son se sabe
// antes de compilar (scan_shared); las demás se siguen copiando, sin coste.

bool inFunction(Compiler* c) {
    return c->depth > 0 && c->depth <= PIECE_MAX_FUNCTIONS;
}

int localIndex(Compiler* c, const char* name) {
    if (!inFunction(c) || !name) return -1;
    KValue v = dc_dict_get(c->open[c->depth - 1].locals, name);
    return kv_is_null(v) ? -1 : (int)kv_to_int64(v);
}

int declareLocal(Compiler* c, const char* name) {
    int found = localIndex(c, name);
    if (found >= 0) return found;
    int d = c->depth - 1;
    if (c->open[d].local_count >= 65535) {
        token_report(KV_NULL, TOKEN_REPORT_ERROR, "too many local variables in one function (at most 65535)");
        c->bc->jump_overflow = true;   // el bytecode no vale
        return 0;
    }
    int idx = (int)c->open[d].local_count++;
    dc_dict_put(c->open[d].locals, name, kv_int(idx));
    return idx;
}

void emitLocalOp(Compiler* c, uint8_t op, int idx) {
    uint16_t i = (uint16_t)idx;
    emitOp(c->bc, op);
    dcb_write(c->bc->buffer, &i, sizeof i);
}

bool isBoxed(Compiler* c, int depth, const char* name) {
    return dc_is_dict(c->open[depth].boxed) && dc_dict_has(c->open[depth].boxed, name);
}

void noteBoxed(Compiler* c, int depth, const char* name) {
    if (!dc_is_dict(c->open[depth].boxed)) c->open[depth].boxed = dc_tree_new();   // a ceros no es KV_NULL
    dc_dict_put(c->open[depth].boxed, name, KV_TRUE);
}

// [v] -> []: una caja nueva con v en la local idx.
void emitNewBox(Compiler* c, int idx) {
    emitMakeArray(c->bc, 1);   // [null] es []: leer da null igual
    emitLocalOp(c, OP_STORE_LOCAL, idx);
}

// [v] -> []: v en la caja que ya hay en la local idx.
static void emitSetBox(Compiler* c, int idx) {
    int value = declareLocal(c, "$box");
    emitLocalOp(c, OP_STORE_LOCAL, value);
    emitLocalOp(c, OP_LOAD_LOCAL, idx);
    emitPushValue(c->bc, kv_int(0));
    emitLocalOp(c, OP_LOAD_LOCAL, value);
    emitOp(c->bc, OP_SET_ITEM);
}

// Un nombre dentro de una función: su local; si no es suya pero es una
// local de una función de fuera (closure), se captura en una local nueva;
// el nombre de la propia función anidada es PIECE_CALLEE. -1: por nombre.
int resolveName(Compiler* c, const char* name) {
    int idx = localIndex(c, name);
    if (idx >= 0 || !name || !inFunction(c) || c->depth < 2) return idx;
    int d = c->depth - 1;
    KValue own = dc_dict_get(c->open[d].tree, "name");
    if (dc_is_string(own) && strcmp(dc_string_chars(own), name) == 0) return PIECE_CALLEE;
    bool outer = false, boxed = false;
    for (int k = d - 1; k >= 0 && !outer; k--) {
        outer = !kv_is_null(dc_dict_get(c->open[k].locals, name));
        boxed = outer && isBoxed(c, k, name);
    }
    if (!outer) return -1;
    idx = declareLocal(c, name);
    if (boxed) noteBoxed(c, d, name);
    KValue s = dc_string_new(name);
    dc_array_push(c->open[d].captures, s);
    dc_release(s);
    return idx;
}

// x = v: la local si existe; si no, por nombre (global o nueva).
void storeName(Compiler* c, const char* name) {
    int idx = resolveName(c, name);
    if (idx == PIECE_CALLEE) idx = -1;   // asignar a su propio nombre: por nombre
    if (idx >= 0 && isBoxed(c, c->depth - 1, name)) emitSetBox(c, idx);
    else if (idx >= 0) emitLocalOp(c, OP_STORE_LOCAL, idx);
    else {
        emitStore(c->bc, name);
        noteDef(c, name);
    }
}

// var x = v: en una función, una local nueva; fuera, global.
void declareName(Compiler* c, const char* name) {
    int d = c->depth - 1;
    if (inFunction(c) && isBoxed(c, d, name)) {
        // En un bucle cada vuelta tiene su variable (como let en
        // JavaScript); si no, la caja es la del principio de la función.
        int idx = declareLocal(c, name);
        if (inLoop(c) || isCaptured(c, d + 1, name)) emitNewBox(c, idx);
        else emitSetBox(c, idx);
    }
    else if (inFunction(c)) emitLocalOp(c, OP_STORE_LOCAL, declareLocal(c, name));
    else {
        emitDeclare(c->bc, name);
        noteDef(c, name);
    }
}

void declareVar(Compiler* c, KValue name, bool constant) {
    declareName(c, token_text(name));
    noteConst(c, token_text(name), constant);
}

void declareEmpty(Compiler* c, const char* name) {
    emitPushNull(c->bc);
    declareName(c, name);
    noteConst(c, name, false);
}

// Paso de for-in: la variable es una local si estamos en una función.
size_t emitForName(Compiler* c, const char* name) {
    if (!inFunction(c)) {
        noteDef(c, name);
        return emitFor(c->bc, name, 0);
    }
    int idx = declareLocal(c, name);
    emitLocalOp(c, OP_FOR_LOCAL, idx);
    size_t position = getCurrentOffset(c->bc);
    bc_jump_t zero = 0;
    dcb_write(c->bc->buffer, &zero, BC_JUMP_SIZE);
    if (isBoxed(c, c->depth - 1, name)) {   // el paso deja el valor sin caja
        emitLocalOp(c, OP_LOAD_LOCAL, idx);
        emitNewBox(c, idx);
    }
    return position;
}
