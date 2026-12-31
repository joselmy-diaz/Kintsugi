// Llamadas: función, método, argumentos y la rama del null de ?. y ??.
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void argumentAdd(Compiler* c, PieceArgs* args, bool spread) {
    if (spread) {
        emitOp(c->bc, OP_ITER);   // lo que se pueda recorrer con for
        args->spreads = true;
        if (args->count < 255) args->map[args->count / 8] |= (uint8_t)(1u << (args->count % 8));
    }
    args->count++;
}

void emitHiddenMethod(Compiler* c, const char* name, uint8_t argc) {
    KValue text = dc_string_new(name);
    emitOpValue(c->bc, OP_CALL_METHOD, text);
    dcb_write(c->bc->buffer, &argc, 1);
    dc_release(text);
}

// [v] -> [v] si no es null; si lo es, salta (la pila, sin él). Devuelve
// el salto por parchear.
size_t emitUnlessNull(Compiler* c) {
    indexOrNull(c);
    Temporary value = emitStoreTemporary(c);
    emitLoadName(c, value.name);
    emitPushNull(c->bc);
    emitOp(c->bc, OP_NEQ);
    size_t skip = emitForwardJump(c, OP_JZ);
    emitLoadName(c, value.name);
    return skip;
}

// Fin de la rama buena de ?.: la otra deja null.
void emitNullResult(Compiler* c, size_t skip) {
    size_t end = emitElse(c, skip);
    emitPushNull(c->bc);
    patchJump(c->bc, end);
}

// Lo de delante está en la pila: si es null, se salta la llamada. El salto por
// parchear va el último en lo que se sabe de ella (call, que puede ser KV_NULL).
KValue callUnlessNull(Compiler* c, KValue call) {
    KValue skip = kv_int((int64_t)emitUnlessNull(c));
    call = listWith(call, skip);
    dc_release(skip);
    return call;
}

// o?.f(x) mira si o es null; o.f?.(x) (Sugar.c lo marca en el token), si lo es o.f.
KValue optionalCallStart(Compiler* c, KValue path, KValue dot) {
    if (!kv_is_true(token_value(dot))) return callUnlessNull(c, callStart(c, path));
    emitLoadPath(c, path);
    dc_release(path);
    return callUnlessNull(c, KV_NULL);
}

KValue callStart(Compiler* c, KValue B) {
    KValue A;
    uint32_t n = dc_array_len(B);
    KValue last = n >= 2 ? dc_array_get(B, n - 1) : KV_NULL;
    A = KV_NULL;
    if (dc_is_string(last)) {
        KValue base = dc_array_new(n - 1);
        for (uint32_t i = 0; i + 1 < n; i++) dc_array_push(base, dc_array_get(B, i));
        emitLoadPath(c, base);
        // [método, "texto del objeto"] (para el error si el objeto es null).
        char text[160] = "";
        size_t len = 0;
        for (uint32_t i = 0; i + 1 < n && len < sizeof text - 1; i++) {
            KValue part = dc_array_get(base, i);
            int w = dc_is_string(part) ? snprintf(text + len, sizeof text - len, "%s%s", i ? "." : "", dc_string_chars(part))
                  : kv_is_number(part) ? snprintf(text + len, sizeof text - len, "[%g]", kv_to_number(part))
                  : -1;
            if (w < 0) { text[0] = '\0'; break; }   // parte del stack: sin nombre
            len += (size_t)w;
        }
        dc_release(base);
        A = dc_array_new(2);
        dc_array_push(A, last);
        KValue t = dc_string_new(len < sizeof text ? text : "");
        dc_array_push(A, t);
        dc_release(t);
    } else {
        emitLoadPath(c, B);
    }
    dc_release(B);
    return A;
}

// [ARGC] o, si alguno lleva ... delante, [ARGC][MAPA].
static void emitArgCount(Compiler* c, const PieceArgs* args) {
    uint8_t n = (uint8_t)args->count;
    dcb_write(c->bc->buffer, &n, 1);
    if (args->spreads) dcb_write(c->bc->buffer, args->map, VM_SPREAD_BYTES(n));
}

void emitCallTo(Compiler* c, KValue call, const PieceArgs* args) {
    static const PieceArgs none;
    if (!args) args = &none;
    if (args->count > 255) piece_error(c, "too many arguments (at most 255)");
    // call: [método, texto del objeto] o [salto] o las tres (call_start).
    uint32_t parts = kv_is_null(call) ? 0 : dc_array_len(call);
    if (parts >= 2) {
        emitOpValue(c->bc, args->spreads ? OP_CALL_METHOD_SPREAD : OP_CALL_METHOD, dc_array_get(call, 0));
        emitArgCount(c, args);
        bcNoteName(c->bc, dc_string_chars(dc_array_get(call, 1)));
    } else if (args->spreads) {
        emitOp(c->bc, OP_CALL_SPREAD);
        emitArgCount(c, args);
    } else {
        emitOpArg(c->bc, (int8_t)args->count);
    }
    if (parts == 0) return;
    KValue last = dc_array_get(call, parts - 1);
    if (kv_is_number(last)) emitNullResult(c, (size_t)kv_to_int64(last));
    dc_release(call);
}
