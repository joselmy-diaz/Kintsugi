// Verificador de bytecode: antes de ejecutar un .kbc se recorre sin
// ejecutarlo, por todos los caminos, y se comprueba lo que el executor (y el
// JIT) dan por supuesto:
//   - los opcodes existen y sus operandos están enteros dentro del código;
//   - los saltos caen en el comienzo de una instrucción, no en medio de otra;
//   - cada instrucción se alcanza siempre con la misma altura de pila, nunca
//     saca más de lo que su función puso, y pertenece a una sola función;
//   - cada TRY y END_TRY casan por todos los caminos (el executor vuelve a la
//     altura de pila del TRY para seguir en su catch);
//   - las locales y las funciones citadas existen;
//   - cada cuerpo empieza por ENTER y no se sale de su función sin RETURN.
// Los tipos de los valores no se miran: eso lo comprueba el executor.
// Lo que no se alcanza (el hueco entre funciones) no se mira: no se ejecuta.
#include "bytecode.h"
#include "VMInstruction.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t depth;   // altura de la pila al llegar + 1 (0: no se ha llegado)
    uint32_t owner;   // 0: código principal; k + 1: función k
    uint32_t tries;   // cuántos TRY hay abiertos
} Seen;

typedef struct {
    DcBuffer*  code;
    size_t     size;
    Seen*      seen;
    uint8_t*   shape;      // SHAPE_*: qué es cada byte
    uint32_t*  work;       // instrucciones por mirar
    size_t     work_count, work_cap;
    uint32_t   functions;
    size_t*    bodies;
    uint32_t*  locals;     // locales de cada función
    size_t     main_start; // tras la tabla de funciones
    uint32_t   tries;      // los TRY abiertos al seguir por donde dice reach
    char*      error;
    size_t     error_size;
} Verify;

enum { SHAPE_NONE = 0, SHAPE_START = 1, SHAPE_INSIDE = 2 };

static bool fail(Verify* v, size_t pc, const char* fmt, ...) {
    if (!v->error || !v->error_size) return false;
    int n = snprintf(v->error, v->error_size, "at byte %zu: ", pc);
    if (n < 0 || (size_t)n >= v->error_size) return false;
    va_list args;
    va_start(args, fmt);
    vsnprintf(v->error + n, v->error_size - (size_t)n, fmt, args);
    va_end(args);
    return false;
}

static bool take(Verify* v, size_t* at, void* out, size_t n) {
    if (n > v->size - *at) return false;
    memcpy(out, v->code->buffer + *at, n);
    *at += n;
    return true;
}

static bool plain_data(KValue value);
static bool plain_item(const char* key, KValue value, void* ud) {
    (void)key;
    if (!plain_data(value)) *(bool*)ud = false;
    return *(bool*)ud;
}

// Un operando solo lleva datos: nada de funciones ni objetos de la VM.
static bool plain_data(KValue value) {
    if (kv_is_null(value) || kv_is_true(value) || kv_is_false(value) || kv_is_number(value) || dc_is_string(value))
        return true;
    if (dc_is_array(value)) {
        for (uint32_t i = 0; i < dc_array_len(value); i++)
            if (!plain_data(dc_array_get(value, i))) return false;
        return true;
    }
    if (!dc_is_dict(value)) return false;
    bool ok = true;
    dc_dict_foreach(value, plain_item, &ok);
    return ok;
}

// [TIPO][VALOR] o una referencia a otro operando, como read_operand en el
// executor. Referencia nueva en *out.
static bool operand(Verify* v, size_t* at, KValue* out) {
    DcBuffer* b = v->code;
    uint8_t type;
    size_t start = *at;
    *out = KV_NULL;
    if (!take(v, at, &type, 1)) return false;
    b->tail = *at;
    if (type == BC_OPERAND_REF) {
        uint64_t distance;
        if (!dc_read_varint(b, &distance) || distance == 0 || distance > start) return false;
        *at = b->tail;
        size_t target = start - (size_t)distance;
        type = (uint8_t)b->buffer[target];
        if (type == BC_OPERAND_REF) return false;
        b->tail = target + 1;
        if (!dc_deserialize(b, (int8_t)type, out)) return false;
    } else {
        if (!dc_deserialize(b, (int8_t)type, out)) return false;
        *at = b->tail;
    }
    if (*at <= v->size && plain_data(*out)) return true;
    dc_release(*out);
    *out = KV_NULL;
    return false;
}

// Se llega a `pc` (desde `from`) con esa altura de pila.
static bool reach(Verify* v, size_t from, int64_t pc, uint32_t depth, uint32_t owner) {
    if (pc < 0 || (uint64_t)pc > v->size) return fail(v, from, "jump out of the program");
    if ((size_t)pc == v->size) {
        // El final del código termina el programa; una función no llega ahí.
        return owner == 0 || fail(v, from, "a function ends without RETURN");
    }
    if ((size_t)pc < v->main_start) return fail(v, from, "jump into the function table");
    if (depth > VM_STACK_MAX) return fail(v, from, "the stack would be too deep");
    if (v->shape[pc] == SHAPE_INSIDE) return fail(v, from, "jump into the middle of an instruction");
    Seen* s = &v->seen[pc];
    if (s->depth) {
        if (s->owner != owner) return fail(v, from, "jump into another function");
        if (s->depth != depth + 1)
            return fail(v, from, "the stack has %u or %u values at byte %lld", s->depth - 1, depth, (long long)pc);
        if (s->tries != v->tries) return fail(v, from, "a try is open or closed depending on the path");
        return true;
    }
    if (v->work_count == v->work_cap) {
        size_t cap = v->work_cap ? v->work_cap * 2 : 64;
        uint32_t* grown = realloc(v->work, cap * sizeof *grown);
        if (!grown) return fail(v, from, "out of memory");
        v->work = grown;
        v->work_cap = cap;
    }
    *s = (Seen){ depth + 1, owner, v->tries };
    v->work[v->work_count++] = (uint32_t)pc;
    return true;
}

// OP_FUNCTIONS, la primera instrucción si hay funciones. Deja sus cuerpos por
// mirar y main_start tras la tabla.
static bool function_table(Verify* v) {
    v->main_start = 0;
    if (v->size == 0 || (uint8_t)v->code->buffer[0] != OP_FUNCTIONS) return true;
    size_t at = 1;
    uint16_t count;
    if (!take(v, &at, &count, sizeof count)) return fail(v, 0, "the function table is cut");
    if (count == 0) { v->main_start = at; return true; }
    v->bodies = calloc(count, sizeof *v->bodies);
    v->locals = calloc(count, sizeof *v->locals);
    bc_jump_t* rel = calloc(count, sizeof *rel);
    bool ok = (v->bodies && v->locals && rel) || fail(v, 0, "out of memory");
    for (uint32_t k = 0; ok && k < count; k++) {
        uint8_t params, flags;
        size_t entry = at;
        ok = (take(v, &at, &rel[k], BC_JUMP_SIZE) && take(v, &at, &params, 1) && take(v, &at, &flags, 1)) ||
             fail(v, entry, "the function table is cut");
        if (ok && (flags & 1)) {
            KValue name;
            ok = operand(v, &at, &name) || fail(v, entry, "bad function name");
            if (ok && !dc_is_string(name)) ok = fail(v, entry, "bad function name");
            dc_release(name);
        }
        if (ok) v->locals[k] = params;
    }
    v->main_start = at;
    v->functions = ok ? count : 0;
    for (uint32_t k = 0; ok && k < count; k++) {
        int64_t body = (int64_t)at + rel[k];
        uint16_t locals;
        if (body < (int64_t)at || (uint64_t)body + 3 > v->size || (uint8_t)v->code->buffer[body] != OP_ENTER) {
            ok = fail(v, 0, "function %u does not start with ENTER", k);
            break;
        }
        memcpy(&locals, v->code->buffer + body + 1, sizeof locals);
        if (locals > v->locals[k]) v->locals[k] = locals;   // como vm_enter_user_function
        v->bodies[k] = (size_t)body;
        ok = reach(v, 0, body, 0, k + 1);
    }
    free(rel);
    return ok;
}

// Una instrucción: sus operandos, lo que saca y pone, y adónde sigue.
static bool instruction(Verify* v, size_t pc) {
    uint32_t owner = v->seen[pc].owner;
    uint32_t depth = v->seen[pc].depth - 1;
    uint8_t op = (uint8_t)v->code->buffer[pc];
    size_t at = pc + 1;
    uint32_t pop = 0, push = 0;
    bool jumps = false, falls = true;
    bc_jump_t offset = 0;
    uint32_t jump_pop = 0;   // cuánto baja la pila si salta
    uint32_t tries = v->seen[pc].tries;
    v->tries = tries;
#define CUT() fail(v, pc, "the instruction is cut")
    switch (op) {
    case OP_PUSH_NULL: case OP_LOAD_CALLEE:
        push = 1;
        break;
    case OP_POP:
        pop = 1;
        break;
    case OP_DUP2:
        pop = 2; push = 4;
        break;
    case OP_NEG: case OP_NOT: case OP_ITER: case OP_AWAIT:
        pop = 1; push = 1;
        break;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW: case OP_EQ: case OP_NEQ:
    case OP_LT: case OP_GT: case OP_LTE: case OP_GTE: case OP_GET_INDEX:
    case OP_GET_INDEX_OR_NULL:
        pop = 2; push = 1;
        break;
    case OP_SET_ITEM:
        pop = 3;
        break;
    case OP_REST:
        break;
    case OP_THROW:
        pop = 1;
        falls = false;
        break;
    case OP_END_TRY:
        if (tries == 0) return fail(v, pc, "END_TRY without a TRY");
        tries--;
        break;
    case OP_TRY:
        // Al catch se llega con este try cerrado y el error en la pila.
        if (!take(v, &at, &offset, BC_JUMP_SIZE)) return CUT();
        if (!reach(v, pc, (int64_t)at + offset, depth + 1, owner)) return false;
        tries++;
        break;
    case OP_RETURN:
        pop = 1;
        falls = false;
        break;
    case OP_MAKE_ARRAY: case OP_MAKE_OBJECT: case OP_CALL: {
        uint8_t count;
        if (!take(v, &at, &count, 1)) return CUT();
        pop = op == OP_MAKE_OBJECT ? 2u * count : op == OP_CALL ? count + 1u : count;
        push = 1;
        break;
    }
    case OP_CALL_SPREAD: {
        uint8_t count, map[VM_SPREAD_BYTES(255)];
        if (!take(v, &at, &count, 1) || !take(v, &at, map, VM_SPREAD_BYTES(count))) return CUT();
        pop = count + 1u; push = 1;
        break;
    }
    case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_FOR_LOCAL: {
        uint16_t idx;
        if (!take(v, &at, &idx, sizeof idx)) return CUT();
        if (owner == 0 || idx >= v->locals[owner - 1]) return fail(v, pc, "there is no local %u", idx);
        if (op == OP_LOAD_LOCAL) push = 1;
        else if (op == OP_STORE_LOCAL) pop = 1;
        else {
            if (!take(v, &at, &offset, BC_JUMP_SIZE)) return CUT();
            pop = push = 2;   // [arreglo][índice] siguen ahí
            jumps = true;
        }
        break;
    }
    case OP_LOAD_FN: {
        uint16_t idx;
        if (!take(v, &at, &idx, sizeof idx)) return CUT();
        if (idx >= v->functions) return fail(v, pc, "there is no function %u", idx);
        push = 1;
        break;
    }
    case OP_CLOSURE: {
        uint16_t idx, slot;
        uint8_t count;
        if (!take(v, &at, &idx, sizeof idx) || !take(v, &at, &count, 1)) return CUT();
        if (idx >= v->functions) return fail(v, pc, "there is no function %u", idx);
        for (uint32_t i = 0; i < count; i++) {
            if (!take(v, &at, &slot, sizeof slot)) return CUT();
            if (slot >= v->locals[idx]) return fail(v, pc, "function %u has no local %u", idx, slot);
        }
        pop = count; push = 1;
        break;
    }
    case OP_ENTER:
        at += sizeof(uint16_t);   // function_table ya vio que cabe
        if (owner == 0 || v->bodies[owner - 1] != pc) return fail(v, pc, "ENTER inside a function");
        break;
    case OP_JMP: case OP_JZ: case OP_JNZ: case OP_JZ_KEEP: case OP_JNZ_KEEP:
        if (!take(v, &at, &offset, BC_JUMP_SIZE)) return CUT();
        jumps = true;
        falls = op != OP_JMP;
        pop = op != OP_JMP;
        jump_pop = op == OP_JZ || op == OP_JNZ;   // *_KEEP: si salta, deja la cima
        break;
    case OP_PUSH_OBJ: case OP_LOAD_VAR: case OP_STORE_VAR: case OP_DECL_VAR: case OP_FOR: case OP_CALL_METHOD:
    case OP_CALL_METHOD_SPREAD: {
        KValue value;
        if (!operand(v, &at, &value)) return fail(v, pc, "bad operand");
        bool ok = true;
        if (op == OP_PUSH_OBJ) push = 1;
        else if (op == OP_LOAD_VAR) {
            // Ruta: nombre, campo... o [true, campo...] desde la cima.
            ok = dc_is_array(value) && dc_array_len(value) > 0;
            KValue first = ok ? dc_array_get(value, 0) : KV_NULL;
            ok = ok && (dc_is_string(first) || kv_is_true(first));
            pop = kv_is_true(first);
            push = 1;
        } else {
            ok = dc_is_string(value);
            if (op == OP_FOR) { pop = push = 2; jumps = true; }
            else if (op != OP_CALL_METHOD && op != OP_CALL_METHOD_SPREAD) pop = 1;
        }
        dc_release(value);
        if (!ok) return fail(v, pc, "bad operand");
        if (op == OP_FOR && !take(v, &at, &offset, BC_JUMP_SIZE)) return CUT();
        if (op == OP_CALL_METHOD || op == OP_CALL_METHOD_SPREAD) {
            uint8_t argc, map[VM_SPREAD_BYTES(255)];
            if (!take(v, &at, &argc, 1)) return CUT();
            if (op == OP_CALL_METHOD_SPREAD && !take(v, &at, map, VM_SPREAD_BYTES(argc))) return CUT();
            pop = argc + 1u; push = 1;
        }
        break;
    }
    case OP_FUNCTIONS:
        return fail(v, pc, "a second function table");
    default:
        return fail(v, pc, "unknown opcode 0x%02X", op);
    }
#undef CUT
    if (depth < pop) return fail(v, pc, "it takes %u values and the stack has %u", pop, depth);
    v->shape[pc] = SHAPE_START;
    for (size_t i = pc + 1; i < at; i++) {
        // Una instrucción a la que ya se llegó, dentro de esta.
        if (v->seen[i].depth) return fail(v, pc, "two instructions overlap");
        v->shape[i] = SHAPE_INSIDE;
    }
    if (jumps && !reach(v, pc, (int64_t)at + offset, depth - jump_pop, owner)) return false;
    v->tries = tries;
    return !falls || reach(v, pc, (int64_t)at, depth - pop + push, owner);
}

bool bcVerify(BcStruct* bc, char* error, size_t error_size) {
    if (error && error_size) error[0] = '\0';
    if (!bc || !bc->buffer) return false;
    Verify v = { .code = bc->buffer, .size = bc->buffer->head, .error = error, .error_size = error_size };
    if (v.size == 0) return true;   // un programa vacío
    if (v.size >= UINT32_MAX) return fail(&v, 0, "the program is too long");
    size_t tail = bc->buffer->tail;
    v.seen = calloc(v.size, sizeof *v.seen);
    v.shape = calloc(v.size, 1);
    bool ok = (v.seen && v.shape) || fail(&v, 0, "out of memory");
    ok = ok && function_table(&v) && reach(&v, 0, (int64_t)v.main_start, 0, 0);
    while (ok && v.work_count > 0) ok = instruction(&v, v.work[--v.work_count]);
    bc->buffer->tail = tail;
    free(v.seen);
    free(v.shape);
    free(v.work);
    free(v.bodies);
    free(v.locals);
    return ok;
}
