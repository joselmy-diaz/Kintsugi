// JIT de base con sljit (docs/implementation/jit.md, fase 2). Ver jit.h.
//
// Qué se compila: un bucle, desde su cabecera (el destino del salto hacia
// atrás) hasta el final de ese salto, o el cuerpo de una función. Se entra al
// ejecutar el salto hacia atrás (op_jmp), al llamar a la función (op_call,
// vm_jit_call, vm_call) o al volver de una llamada; vm_jit_run va de un código
// a otro. El código sale:
//   - al saltar fuera del bucle o al acabarlo (vm->pc en el destino);
//   - al entrar en una función o volver de ella (CALL, RETURN), y cuando una
//     instrucción ejecutada por el intérprete cambia el flujo (FOR al terminar...);
//   - con un error, un await que suspende o el presupuesto agotado.
//
// Registros: S0 = vm, S1 = ctx, S2 = un valor que sobrevive a una llamada.
#include "jit.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#if VM_HAS_JIT
#include "sljitLir.h"
#endif

static _Atomic int g_mode = -1;

JitMode vm_jit_mode(void) {
#if !VM_HAS_JIT
    return JIT_MODE_OFF;
#else
    int m = atomic_load_explicit(&g_mode, memory_order_relaxed);
    if (m >= 0) return (JitMode)m;
    const char* e = getenv("KINTSUGI_JIT");
    m = JIT_MODE_ON;
    if (e && (!strcmp(e, "off") || !strcmp(e, "0") || !strcmp(e, "no"))) m = JIT_MODE_OFF;
    else if (e && !strcmp(e, "always")) m = JIT_MODE_ALWAYS;
    atomic_store_explicit(&g_mode, m, memory_order_relaxed);
    return (JitMode)m;
#endif
}

void vm_jit_set_mode(JitMode mode) { atomic_store(&g_mode, (int)mode); }

#if VM_HAS_JIT

// Vueltas de un salto hacia atrás antes de compilar su bucle, y llamadas a una
// función antes de compilarla (modo on).
#define JIT_LOOP_TURNS 32
#define JIT_CALLS 100

// Estado de un salto o de un OP_ENTER en su casilla BcFast (sin end: no es un
// operando): cell = vueltas o llamadas; field = 0 sin intentar, 1 no se puede, k + 2 = código k.
#define JIT_FAILED 1u

// El código de un bytecode y las constantes que usa (con su referencia).
struct BcJit {
    void**  code;
    size_t  count, cap;
    // Dónde se vuelve a entrar al volver de una función (la instrucción tras
    // un CALL del bucle): tabla abierta pc -> código (pc 0 = libre).
    struct { size_t pc; void* code; }* resume;
    size_t  resume_count, resume_cap;   // cap: potencia de 2
    KValue* held;
    size_t  held_count, held_cap;
};

void vm_jit_free(BcStruct* bc) {
    struct BcJit* j = bc ? bc->jit : NULL;
    if (!j) return;
    for (size_t i = 0; i < j->count; i++) sljit_free_code(j->code[i], NULL);
    for (size_t i = 0; i < j->held_count; i++) dc_release(j->held[i]);
    free(j->code);
    free(j->held);
    free(j->resume);
    free(j);
    bc->jit = NULL;
}

static struct BcJit* jit_of(BcStruct* bc) {
    if (!bc->jit) bc->jit = calloc(1, sizeof *bc->jit);
    return bc->jit;
}

static bool jit_hold(struct BcJit* j, KValue v) {
    if (j->held_count == j->held_cap) {
        size_t cap = j->held_cap ? j->held_cap * 2 : 8;
        KValue* n = realloc(j->held, cap * sizeof *n);
        if (!n) return false;
        j->held = n;
        j->held_cap = cap;
    }
    j->held[j->held_count++] = v;
    return true;
}

static void resume_put(struct BcJit* j, size_t pc, void* code) {
    if ((j->resume_count + 1) * 2 > j->resume_cap) {
        size_t cap = j->resume_cap ? j->resume_cap * 2 : 16;
        void* n = calloc(cap, sizeof *j->resume);
        if (!n) return;
        __typeof__(j->resume) old = j->resume;
        size_t old_cap = j->resume_cap;
        j->resume = n;
        j->resume_cap = cap;
        j->resume_count = 0;
        for (size_t i = 0; i < old_cap; i++) if (old[i].pc) resume_put(j, old[i].pc, old[i].code);
        free(old);
    }
    size_t mask = j->resume_cap - 1;
    for (size_t i = (pc * 0x9E3779B97F4A7C15ull) >> 40 & mask;; i = (i + 1) & mask) {
        if (j->resume[i].pc == pc) return;   // ya lo tiene otro bucle (el de dentro)
        if (!j->resume[i].pc) {
            j->resume[i].pc = pc;
            j->resume[i].code = code;
            j->resume_count++;
            return;
        }
    }
}

JitCode vm_jit_resume(VM* vm, size_t pc) {
    struct BcJit* j = vm->bytecode->jit;
    if (!j || !j->resume_cap || !pc) return NULL;
    size_t mask = j->resume_cap - 1;
    for (size_t i = (pc * 0x9E3779B97F4A7C15ull) >> 40 & mask;; i = (i + 1) & mask) {
        if (j->resume[i].pc == pc) return (JitCode)j->resume[i].code;
        if (!j->resume[i].pc) return NULL;
    }
}

// ---------------------------------------------------------------------------
// Decodificar el bucle
// ---------------------------------------------------------------------------

typedef struct {
    size_t   pc, next;
    uint8_t  op;
    int64_t  target;     // saltos: destino
    uint16_t idx;        // LOAD_LOCAL / STORE_LOCAL / LOAD_FN
    uint8_t  argc;       // CALL
    bool     has_const;  // PUSH_OBJ: constante conocida
    KValue   constant;
} JitInstr;

static bool read_at(const DcBuffer* b, size_t at, void* out, size_t n) {
    if (at + n > b->head) return false;
    memcpy(out, b->buffer + at, n);
    return true;
}

// Una instrucción en pc: su longitud y lo que el compilador necesita.
// false si no se sabe leer (entonces el bucle no se compila).
static bool decode(VM* vm, size_t pc, JitInstr* in) {
    const DcBuffer* b = vm->bytecode->buffer;
    memset(in, 0, sizeof *in);
    in->pc = pc;
    in->op = (uint8_t)b->buffer[pc];
    size_t at = pc + 1;
    switch (in->op) {
    case OP_PUSH_NULL: case OP_POP: case OP_DUP2: case OP_ADD: case OP_SUB:
    case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW: case OP_NEG: case OP_NOT: case OP_EQ:
    case OP_NEQ: case OP_LT: case OP_GT: case OP_LTE: case OP_GTE: case OP_GET_INDEX:
    case OP_GET_INDEX_OR_NULL:
    case OP_SET_ITEM: case OP_ITER: case OP_RETURN:
    case OP_LOAD_CALLEE: case OP_AWAIT:
    case OP_END_TRY: case OP_THROW: case OP_REST:
        break;
    case OP_TRY:   // el salto al catch lo da vm_error_catch, fuera del código compilado
        at += BC_JUMP_SIZE;
        break;
    case OP_MAKE_ARRAY: case OP_MAKE_OBJECT:
        at += 1;
        break;
    case OP_CALL:
        if (!read_at(b, at, &in->argc, 1)) return false;
        at += 1;
        break;
    case OP_CALL_SPREAD: {
        uint8_t count;
        if (!read_at(b, at, &count, 1)) return false;
        at += 1 + VM_SPREAD_BYTES(count);
        break;
    }
    case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_LOAD_FN: case OP_ENTER:
        if (!read_at(b, at, &in->idx, 2)) return false;
        at += 2;
        break;
    case OP_FOR_LOCAL:
        at += 2 + BC_JUMP_SIZE;
        break;
    case OP_JMP: case OP_JZ: case OP_JNZ: case OP_JZ_KEEP: case OP_JNZ_KEEP: {
        bc_jump_t off;
        if (!read_at(b, at, &off, BC_JUMP_SIZE)) return false;
        at += BC_JUMP_SIZE;
        in->target = (int64_t)at + off;
        break;
    }
    case OP_PUSH_OBJ: case OP_LOAD_VAR: case OP_STORE_VAR: case OP_DECL_VAR:
    case OP_FOR: case OP_CALL_METHOD: case OP_CALL_METHOD_SPREAD: {
        KValue v;
        size_t next;
        if (!vm_jit_operand(vm, at, &v, &next)) return false;
        at = next;
        // Un [] o un {} no es una constante: cada vez es uno nuevo (lo hace el intérprete).
        if (in->op == OP_PUSH_OBJ && !dc_is_array(v) && !dc_is_dict(v)) {
            in->has_const = true;
            in->constant = v;   // la referencia pasa a in
        } else {
            dc_release(v);
        }
        if (in->op == OP_FOR) at += BC_JUMP_SIZE;
        if (in->op == OP_CALL_METHOD) at += 1;
        if (in->op == OP_CALL_METHOD_SPREAD) {
            uint8_t count;
            if (!read_at(b, at, &count, 1)) return false;
            at += 1 + VM_SPREAD_BYTES(count);
        }
        break;
    }
    case OP_CLOSURE: {
        uint8_t count;
        if (!read_at(b, at + 2, &count, 1)) return false;
        at += 3 + (size_t)count * 2;
        break;
    }
    default:   // OP_FUNCTIONS y los desconocidos
        return false;
    }
    if (at > b->head) {
        if (in->has_const) dc_release(in->constant);
        return false;
    }
    in->next = at;
    return true;
}

// ---------------------------------------------------------------------------
// Generar código
// ---------------------------------------------------------------------------

#define R0 SLJIT_R0
#define R1 SLJIT_R1
#define R2 SLJIT_R2
#define R3 SLJIT_R3
#define VMR SLJIT_S0
#define CTX SLJIT_S1
#define KEEP SLJIT_S2
#define M(off) SLJIT_MEM1(VMR), (sljit_sw)(off)
#define IMM(x) SLJIT_IMM, (sljit_sw)(x)
#define REG(r) (r), 0

#define OFF_SP     offsetof(VM, sp)
#define OFF_STACK  offsetof(VM, stack)
#define OFF_CAP    offsetof(VM, stack_capacity)
#define OFF_DEPTH  offsetof(VM, call_depth)
#define OFF_LOCALS offsetof(VM, locals)
#define OFF_PC     offsetof(VM, pc)
#define OFF_RUN    offsetof(VM, running)
#define OFF_FRAMES offsetof(VM, call_stack)

#define TAG_INT    ((sljit_sw)KV_TAG(KT_INT))
#define TAG_HANDLE ((sljit_sw)KV_TAG(KT_HANDLE))
// Los 64 bits de un valor (KV64), para compararlos o escribirlos en el código.
static sljit_sw kv_word(KValue v) {
    sljit_sw w;
    memcpy(&w, &v, sizeof w);
    return w;
}
#define BITS_NULL  kv_word(KV_NULL)
#define BITS_FALSE kv_word(KV_FALSE)
#define BITS_TRUE  kv_word(KV_TRUE)

typedef struct {
    struct sljit_compiler* c;
    size_t start, end;
    struct sljit_label** labels;   // por pc - start (solo en el comienzo de cada instrucción)
    // Saltos a una instrucción del bucle, para resolver al final.
    struct { struct sljit_jump* jump; size_t pc; }* fix;
    size_t fix_count, fix_cap;
    struct sljit_label* ret_r0;    // return R0
    size_t functions;   // las del programa (LOAD_FN)
} Gen;

static bool gen_fix(Gen* g, struct sljit_jump* jump, size_t pc) {
    if (g->fix_count == g->fix_cap) {
        size_t cap = g->fix_cap ? g->fix_cap * 2 : 32;
        void* n = realloc(g->fix, cap * sizeof *g->fix);
        if (!n) return false;
        g->fix = n;
        g->fix_cap = cap;
    }
    g->fix[g->fix_count].jump = jump;
    g->fix[g->fix_count].pc = pc;
    g->fix_count++;
    return true;
}

static void call1(Gen* g, void* fn) {
    sljit_emit_icall(g->c, SLJIT_CALL, SLJIT_ARGS1(W, W), IMM(fn));
}

// Sale con vm->pc = pc y el estado dado.
static void emit_exit(Gen* g, size_t pc, long status) {
    sljit_emit_op1(g->c, SLJIT_MOV, M(OFF_PC), IMM(pc));
    sljit_emit_return(g->c, SLJIT_MOV, IMM(status));
}

static bool inside(const Gen* g, size_t pc, const bool* starts) {
    return pc >= g->start && pc < g->end && starts[pc - g->start];
}

// Salto a pc: a su etiqueta si es una instrucción del bucle; si no, sale
// ahí al intérprete.
static bool emit_goto(Gen* g, struct sljit_jump* jump, size_t pc, const bool* starts) {
    if (inside(g, pc, starts)) return gen_fix(g, jump, pc);
    sljit_set_label(jump, sljit_emit_label(g->c));
    emit_exit(g, pc, JIT_EXIT);
    return true;
}

// Retain o release del valor en reg si es un handle (la llamada pierde R0-R3).
static void emit_ref(Gen* g, sljit_s32 reg, void* fn) {
    struct sljit_compiler* c = g->c;
    sljit_emit_op2(c, SLJIT_AND, REG(R3), REG(reg), IMM(KV_TAG_MASK));
    struct sljit_jump* skip = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(R3), IMM(TAG_HANDLE));
    if (reg != R0) sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(reg));
    call1(g, fn);
    sljit_set_label(skip, sljit_emit_label(c));
}

// Push de KEEP (el llamador ya comprobó la capacidad).
static void emit_push_keep(Gen* g) {
    struct sljit_compiler* c = g->c;
    sljit_emit_op1(c, SLJIT_MOV, REG(R0), M(OFF_SP));
    sljit_emit_op1(c, SLJIT_MOV, REG(R1), M(OFF_STACK));
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM2(R1, R0), 3, REG(KEEP));
    sljit_emit_op2(c, SLJIT_ADD, M(OFF_SP), REG(R0), IMM(1));
}

// Salta a slow si no hay sitio para n valores más en la pila.
static void need_room(Gen* g, struct sljit_jump** slow) {
    struct sljit_compiler* c = g->c;
    sljit_emit_op1(c, SLJIT_MOV, REG(R0), M(OFF_SP));
    sljit_emit_op1(c, SLJIT_MOV, REG(R1), M(OFF_CAP));
    *slow = sljit_emit_cmp(c, SLJIT_GREATER_EQUAL, REG(R0), REG(R1));
}

// Salta a slow si la pila tiene menos de n valores.
static struct sljit_jump* need_values(Gen* g, size_t n) {
    sljit_emit_op1(g->c, SLJIT_MOV, REG(R0), M(OFF_SP));
    return sljit_emit_cmp(g->c, SLJIT_LESS, REG(R0), IMM(n));
}

// R1 = dirección de la local idx del marco actual; salta a slow si no hay.
static void local_addr(Gen* g, uint16_t idx, struct sljit_jump** slow1, struct sljit_jump** slow2) {
    struct sljit_compiler* c = g->c;
    sljit_emit_op1(c, SLJIT_MOV, REG(R1), M(OFF_DEPTH));
    *slow1 = sljit_emit_cmp(c, SLJIT_EQUAL, REG(R1), IMM(0));
    // R1 = &vm->call_stack[depth - 1]
    sljit_emit_op2(c, SLJIT_MUL, REG(R1), REG(R1), IMM(sizeof(CallFrame)));
    sljit_emit_op2(c, SLJIT_ADD, REG(R1), REG(R1), M(OFF_FRAMES));   // call_stack es un puntero
    sljit_sw frame = -(sljit_sw)sizeof(CallFrame);
    sljit_emit_op1(c, SLJIT_MOV_U16, REG(R2), SLJIT_MEM1(R1), frame + (sljit_sw)offsetof(CallFrame, nlocals));
    *slow2 = sljit_emit_cmp(c, SLJIT_LESS_EQUAL, REG(R2), IMM(idx));
    sljit_emit_op1(c, SLJIT_MOV, REG(R2), SLJIT_MEM1(R1), frame + (sljit_sw)offsetof(CallFrame, locals_base));
    sljit_emit_op1(c, SLJIT_MOV, REG(R1), M(OFF_LOCALS));
    sljit_emit_op2(c, SLJIT_ADD, REG(R2), REG(R2), IMM(idx));
    sljit_emit_op2(c, SLJIT_SHL, REG(R2), REG(R2), IMM(3));
    sljit_emit_op2(c, SLJIT_ADD, REG(R1), REG(R1), REG(R2));
}

// Los dos de la cima, a en R2 y b en R3 (R0 = sp, R1 = stack); salta a
// slow si alguno no es un entero inmediato.
static void two_ints(Gen* g, struct sljit_jump** s1, struct sljit_jump** s2, struct sljit_jump** s3) {
    struct sljit_compiler* c = g->c;
    *s1 = need_values(g, 2);
    sljit_emit_op1(c, SLJIT_MOV, REG(R1), M(OFF_STACK));
    // a = stack[sp-2], b = stack[sp-1]
    sljit_emit_op2(c, SLJIT_SHL, REG(R2), REG(R0), IMM(3));
    sljit_emit_op2(c, SLJIT_ADD, REG(R1), REG(R1), REG(R2));        // R1 = &stack[sp]
    sljit_emit_op1(c, SLJIT_MOV, REG(R2), SLJIT_MEM1(R1), -16);
    sljit_emit_op1(c, SLJIT_MOV, REG(R3), SLJIT_MEM1(R1), -8);
    sljit_emit_op2(c, SLJIT_AND, REG(KEEP), REG(R2), IMM(KV_TAG_MASK));
    *s2 = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(KEEP), IMM(TAG_INT));
    sljit_emit_op2(c, SLJIT_AND, REG(KEEP), REG(R3), IMM(KV_TAG_MASK));
    *s3 = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(KEEP), IMM(TAG_INT));
    // A int64 con signo.
    sljit_emit_op2(c, SLJIT_SHL, REG(R2), REG(R2), IMM(16));
    sljit_emit_op2(c, SLJIT_ASHR, REG(R2), REG(R2), IMM(16));
    sljit_emit_op2(c, SLJIT_SHL, REG(R3), REG(R3), IMM(16));
    sljit_emit_op2(c, SLJIT_ASHR, REG(R3), REG(R3), IMM(16));
}

// Deja v (en reg) en stack[sp-2] y baja sp en uno (R0 = sp, R1 = &stack[sp]).
static void store_result(Gen* g, sljit_s32 reg) {
    struct sljit_compiler* c = g->c;
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(R1), -16, REG(reg));
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(R1), -8, IMM(BITS_NULL));
    sljit_emit_op2(c, SLJIT_SUB, M(OFF_SP), REG(R0), IMM(1));
}

// Instrucción a cargo del intérprete. Sigue en next si vm_jit_step dice
// JIT_CONTINUE; si no, devuelve lo que dijo.
static void emit_step(Gen* g, const JitInstr* in) {
    struct sljit_compiler* c = g->c;
    sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
    sljit_emit_op1(c, SLJIT_MOV, REG(R1), REG(CTX));
    sljit_emit_op1(c, SLJIT_MOV, REG(R2), IMM(in->pc));
    sljit_emit_op1(c, SLJIT_MOV, REG(R3), IMM(in->next));
    sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS4(W, P, P, W, W), IMM(vm_jit_step));
    struct sljit_jump* j = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(R0), IMM(JIT_CONTINUE));
    sljit_set_label(j, g->ret_r0);
}

static bool numeric_op(uint8_t op) {
    switch (op) {
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW:
    case OP_LT: case OP_GT: case OP_LTE: case OP_GTE:
        return true;
    default:
        return false;
    }
}

// El camino lento: con números, vm_jit_numbers; si no puede, el intérprete.
static void emit_slow(Gen* g, const JitInstr* in) {
    struct sljit_compiler* c = g->c;
    struct sljit_jump* done = NULL;
    if (numeric_op(in->op)) {
        sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
        sljit_emit_op1(c, SLJIT_MOV, REG(R1), IMM(in->op));
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(W, P, W), IMM(vm_jit_numbers));
        done = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(R0), IMM(0));
    }
    emit_step(g, in);
    if (done) sljit_set_label(done, sljit_emit_label(c));
}

// Resultado de una comparación de enteros (R2 op R3) como booleano.
static void emit_cmp_result(Gen* g, sljit_s32 type) {
    struct sljit_compiler* c = g->c;
    sljit_s32 flags = (type == SLJIT_EQUAL || type == SLJIT_NOT_EQUAL) ? SLJIT_SET_Z : SLJIT_SET(type & ~1);
    sljit_emit_op2u(c, SLJIT_SUB | flags, REG(R2), REG(R3));
    sljit_emit_op_flags(c, SLJIT_MOV, REG(R2), type);
    sljit_emit_op2(c, SLJIT_ADD, REG(R2), REG(R2), IMM(BITS_FALSE));   // true = false + 1
}

static bool emit_instr(Gen* g, struct BcJit* j, JitInstr* in, const bool* starts) {
    struct sljit_compiler* c = g->c;
    // Saltos del camino rápido al lento (intérprete) de esta instrucción.
    struct sljit_jump* slow[6] = {0};
    int ns = 0;
    bool fast = true;   // hay camino rápido (al acabar, salta a la siguiente)

    switch (in->op) {
    case OP_CALL:
        // A una función del programa entra vm_jit_call; lo demás, por el intérprete.
        sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
        sljit_emit_op1(c, SLJIT_MOV, REG(R1), REG(CTX));
        sljit_emit_op1(c, SLJIT_MOV, REG(R2), IMM(in->argc));
        sljit_emit_op1(c, SLJIT_MOV, REG(R3), IMM(in->next));
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS4(W, P, P, W, W), IMM(vm_jit_call));
        sljit_set_label(sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(R0), IMM(0)), g->ret_r0);
        fast = false;
        break;
    case OP_RETURN:
        sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS1(W, P), IMM(vm_jit_return));
        sljit_set_label(sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(R0), IMM(0)), g->ret_r0);
        fast = false;
        break;
    case OP_LOAD_FN: case OP_LOAD_CALLEE:
        if (in->op == OP_LOAD_FN && in->idx >= g->functions) { fast = false; break; }
        sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
        sljit_emit_op1(c, SLJIT_MOV, REG(R1), IMM(in->op == OP_LOAD_FN ? in->idx : -1));
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2V(P, W), IMM(vm_jit_load_fn));
        return true;

    case OP_PUSH_NULL:
    case OP_PUSH_OBJ: {
        if (in->op == OP_PUSH_OBJ && !in->has_const) { fast = false; break; }
        KValue v = in->op == OP_PUSH_NULL ? KV_NULL : in->constant;
        if (in->has_const) {
            if (kv_is_handle(v) && !jit_hold(j, v)) { dc_release(v); in->has_const = false; return false; }
            if (!kv_is_handle(v)) dc_release(v);
            in->has_const = false;   // ya es de j (o no tenía referencia)
        }
        need_room(g, &slow[ns++]);
        sljit_emit_op1(c, SLJIT_MOV, REG(KEEP), IMM(kv_word(v)));
        if (kv_is_handle(v)) {
            sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(KEEP));
            call1(g, (void*)dc_retain);
        }
        emit_push_keep(g);
        break;
    }

    case OP_POP:
        slow[ns++] = need_values(g, 1);
        sljit_emit_op2(c, SLJIT_SUB, REG(R0), REG(R0), IMM(1));
        sljit_emit_op1(c, SLJIT_MOV, M(OFF_SP), REG(R0));
        sljit_emit_op1(c, SLJIT_MOV, REG(R1), M(OFF_STACK));
        sljit_emit_op2(c, SLJIT_SHL, REG(R0), REG(R0), IMM(3));
        sljit_emit_op2(c, SLJIT_ADD, REG(R1), REG(R1), REG(R0));
        sljit_emit_op1(c, SLJIT_MOV, REG(R2), SLJIT_MEM1(R1), 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(R1), 0, IMM(BITS_NULL));
        emit_ref(g, R2, (void*)dc_release);
        break;

    case OP_LOAD_LOCAL:
        need_room(g, &slow[ns++]);
        local_addr(g, in->idx, &slow[ns], &slow[ns + 1]);
        ns += 2;
        sljit_emit_op1(c, SLJIT_MOV, REG(KEEP), SLJIT_MEM1(R1), 0);
        emit_ref(g, KEEP, (void*)dc_retain);
        emit_push_keep(g);
        break;

    case OP_STORE_LOCAL:
        slow[ns++] = need_values(g, 1);
        local_addr(g, in->idx, &slow[ns], &slow[ns + 1]);
        ns += 2;
        // valor = pop; old = *slot; *slot = valor; release(old)
        sljit_emit_op1(c, SLJIT_MOV, REG(R0), M(OFF_SP));
        sljit_emit_op2(c, SLJIT_SUB, REG(R0), REG(R0), IMM(1));
        sljit_emit_op1(c, SLJIT_MOV, M(OFF_SP), REG(R0));
        sljit_emit_op1(c, SLJIT_MOV, REG(R2), M(OFF_STACK));
        sljit_emit_op2(c, SLJIT_SHL, REG(R0), REG(R0), IMM(3));
        sljit_emit_op2(c, SLJIT_ADD, REG(R2), REG(R2), REG(R0));
        sljit_emit_op1(c, SLJIT_MOV, REG(R3), SLJIT_MEM1(R2), 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(R2), 0, IMM(BITS_NULL));
        sljit_emit_op1(c, SLJIT_MOV, REG(KEEP), SLJIT_MEM1(R1), 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(R1), 0, REG(R3));
        emit_ref(g, KEEP, (void*)dc_release);
        break;

    case OP_ADD:
    case OP_SUB:
    case OP_MUL: {
        two_ints(g, &slow[0], &slow[1], &slow[2]);
        ns = 3;
        sljit_s32 op = in->op == OP_ADD ? SLJIT_ADD : in->op == OP_SUB ? SLJIT_SUB : SLJIT_MUL;
        if (in->op == OP_MUL) {
            sljit_emit_op2(c, SLJIT_MUL | SLJIT_SET_OVERFLOW, REG(R2), REG(R2), REG(R3));
            slow[ns++] = sljit_emit_jump(c, SLJIT_OVERFLOW);
        } else {
            sljit_emit_op2(c, op, REG(R2), REG(R2), REG(R3));
        }
        // ¿Cabe en 48 bits? Si no, el intérprete lo pasa a caja o a double.
        sljit_emit_op2(c, SLJIT_SHL, REG(R3), REG(R2), IMM(16));
        sljit_emit_op2(c, SLJIT_ASHR, REG(R3), REG(R3), IMM(16));
        slow[ns++] = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(R3), REG(R2));
        sljit_emit_op2(c, SLJIT_AND, REG(R2), REG(R2), IMM(KV_PAYLOAD_MASK));
        sljit_emit_op2(c, SLJIT_OR, REG(R2), REG(R2), IMM(TAG_INT));
        store_result(g, R2);
        break;
    }

    case OP_LT: case OP_GT: case OP_LTE: case OP_GTE: case OP_EQ: case OP_NEQ: {
        two_ints(g, &slow[0], &slow[1], &slow[2]);
        ns = 3;
        sljit_s32 type = in->op == OP_LT ? SLJIT_SIG_LESS : in->op == OP_GT ? SLJIT_SIG_GREATER
                       : in->op == OP_LTE ? SLJIT_SIG_LESS_EQUAL : in->op == OP_GTE ? SLJIT_SIG_GREATER_EQUAL
                       : in->op == OP_EQ ? SLJIT_EQUAL : SLJIT_NOT_EQUAL;
        emit_cmp_result(g, type);
        store_result(g, R2);
        break;
    }

    case OP_JMP: {
        size_t t = (size_t)in->target;
        if (in->target <= (int64_t)in->pc) {
            // Hacia atrás: presupuesto y running, como el despacho del intérprete.
            sljit_emit_op1(c, SLJIT_MOV_U8, REG(R0), M(OFF_RUN));
            struct sljit_jump* stop = sljit_emit_cmp(c, SLJIT_EQUAL, REG(R0), IMM(0));
            sljit_emit_op1(c, SLJIT_MOV, REG(R0), SLJIT_MEM1(CTX), offsetof(JitCtx, budget));
            sljit_emit_op2(c, SLJIT_SUB, REG(R0), REG(R0), IMM(1));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(CTX), offsetof(JitCtx, budget), REG(R0));
            struct sljit_jump* out = sljit_emit_cmp(c, SLJIT_EQUAL, REG(R0), IMM(0));
            struct sljit_jump* go = sljit_emit_jump(c, SLJIT_JUMP);
            if (!emit_goto(g, go, t, starts)) return false;
            struct sljit_label* l = sljit_emit_label(c);
            sljit_set_label(stop, l);
            sljit_set_label(out, l);
            emit_exit(g, t, JIT_RETURN);
        } else {
            if (!emit_goto(g, sljit_emit_jump(c, SLJIT_JUMP), t, starts)) return false;
        }
        return true;   // sin camino lento ni caída a la siguiente
    }

    case OP_JZ:
    case OP_JNZ: {
        bool on_true = in->op == OP_JNZ;
        size_t t = (size_t)in->target;
        slow[ns++] = need_values(g, 1);
        sljit_emit_op2(c, SLJIT_SUB, REG(R0), REG(R0), IMM(1));
        sljit_emit_op1(c, SLJIT_MOV, REG(R1), M(OFF_STACK));
        sljit_emit_op2(c, SLJIT_SHL, REG(R2), REG(R0), IMM(3));
        sljit_emit_op2(c, SLJIT_ADD, REG(R1), REG(R1), REG(R2));
        sljit_emit_op1(c, SLJIT_MOV, REG(R2), SLJIT_MEM1(R1), 0);
        // JZ: true sigue y false/null salta (JNZ, al revés); otro: vm_jit_pop_truthy.
        struct sljit_jump* is_true = sljit_emit_cmp(c, SLJIT_EQUAL, REG(R2), IMM(BITS_TRUE));
        struct sljit_jump* is_false = sljit_emit_cmp(c, SLJIT_EQUAL, REG(R2), IMM(BITS_FALSE));
        struct sljit_jump* is_null = sljit_emit_cmp(c, SLJIT_EQUAL, REG(R2), IMM(BITS_NULL));
        sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
        call1(g, (void*)vm_jit_pop_truthy);
        struct sljit_jump* t_cont = sljit_emit_cmp(c, on_true ? SLJIT_EQUAL : SLJIT_NOT_EQUAL, REG(R0), IMM(0));
        struct sljit_jump* t_jump = sljit_emit_jump(c, SLJIT_JUMP);
        // Booleano o null: sacarlo (sin referencia).
        struct sljit_label* pop_jump = sljit_emit_label(c);
        if (on_true) sljit_set_label(is_true, pop_jump);
        else {
            sljit_set_label(is_false, pop_jump);
            sljit_set_label(is_null, pop_jump);
        }
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(R1), 0, IMM(BITS_NULL));
        sljit_emit_op1(c, SLJIT_MOV, M(OFF_SP), REG(R0));
        struct sljit_label* do_jump = sljit_emit_label(c);
        sljit_set_label(t_jump, do_jump);
        if (!emit_goto(g, sljit_emit_jump(c, SLJIT_JUMP), t, starts)) return false;
        struct sljit_label* pop_next = sljit_emit_label(c);
        if (on_true) {
            sljit_set_label(is_false, pop_next);
            sljit_set_label(is_null, pop_next);
        } else sljit_set_label(is_true, pop_next);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(R1), 0, IMM(BITS_NULL));
        sljit_emit_op1(c, SLJIT_MOV, M(OFF_SP), REG(R0));
        sljit_set_label(t_cont, sljit_emit_label(c));
        break;
    }

    case OP_JZ_KEEP:
    case OP_JNZ_KEEP: {
        size_t t = (size_t)in->target;
        slow[ns++] = need_values(g, 1);
        sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
        sljit_emit_op1(c, SLJIT_MOV, REG(R1), IMM(in->op == OP_JNZ_KEEP));
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(W, P, W), IMM(vm_jit_keep));
        struct sljit_jump* cont = sljit_emit_cmp(c, SLJIT_EQUAL, REG(R0), IMM(0));
        if (!emit_goto(g, sljit_emit_jump(c, SLJIT_JUMP), t, starts)) return false;
        sljit_set_label(cont, sljit_emit_label(c));
        break;
    }

    default:
        fast = false;
        break;
    }

    if (!fast) {
        emit_slow(g, in);
        return true;
    }
    struct sljit_jump* done = sljit_emit_jump(c, SLJIT_JUMP);
    struct sljit_label* slow_l = sljit_emit_label(c);
    for (int i = 0; i < ns; i++) if (slow[i]) sljit_set_label(slow[i], slow_l);
    emit_slow(g, in);
    sljit_set_label(done, sljit_emit_label(c));
    return true;
}

// LOAD_VAR / STORE_VAR por su celda (vm_jit_load_var); si no está, el intérprete.
static void emit_var(Gen* g, BcFast* fs, const JitInstr* in) {
    struct sljit_compiler* c = g->c;
    sljit_emit_op1(c, SLJIT_MOV, REG(R0), REG(VMR));
    sljit_emit_op1(c, SLJIT_MOV, REG(R1), IMM(fs));
    sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(W, P, P),
                     IMM(in->op == OP_LOAD_VAR ? (void*)vm_jit_load_var : (void*)vm_jit_store_var));
    struct sljit_jump* done = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, REG(R0), IMM(0));
    emit_step(g, in);
    sljit_set_label(done, sljit_emit_label(c));
}

// Las que pueden entrar en una función del programa: al volver, el bucle sigue.
static bool is_call(uint8_t op) {
    return op == OP_CALL || op == OP_CALL_METHOD || op == OP_CALL_SPREAD || op == OP_CALL_METHOD_SPREAD;
}

/* La primera vez, sljit mira la CPU y cómo pedir memoria ejecutable, sin cerrojo; y con
   `parallel` varios hilos pueden compilar a la vez. Una función vacía lo deja hecho. */
static void prepare_sljit(void) {
    struct sljit_compiler* first = sljit_create_compiler(NULL);
    if (!first) return;
    sljit_emit_enter(first, 0, SLJIT_ARGS0V(), 1, 0, 0);
    sljit_emit_return_void(first);
    void* code = sljit_generate_code(first, 0, NULL);
    if (code) sljit_free_code(code, NULL);
    sljit_free_compiler(first);
}

// Un bucle o el cuerpo de una función.
static void* compile_range(VM* vm, size_t start, size_t end) {
    size_t n = end - start;
    BcStruct* bc = vm->bytecode;
    // El código escribe true como false + 1 y mira 8 bytes por valor.
    if (sizeof(KValue) != 8 || kv_word(KV_TRUE) != kv_word(KV_FALSE) + 1) return NULL;
    struct BcJit* j = jit_of(bc);
    if (!j) return NULL;
    JitInstr* ins = calloc(n, sizeof *ins);
    bool* starts = calloc(n, sizeof *starts);
    struct sljit_label** labels = calloc(n, sizeof *labels);
    size_t count = 0;
    void* code = NULL;
    Gen g = { .start = start, .end = end, .labels = labels, .functions = vm->function_count };
    if (!ins || !starts || !labels) goto out;
    for (size_t pc = start; pc < end; ) {
        if (!decode(vm, pc, &ins[count])) goto out;
        starts[pc - start] = true;
        pc = ins[count++].next;
        if (pc > end) goto out;
    }

    static pthread_once_t ready = PTHREAD_ONCE_INIT;
    pthread_once(&ready, prepare_sljit);
    g.c = sljit_create_compiler(NULL);
    if (!g.c) goto out;
    struct sljit_compiler* c = g.c;
    sljit_emit_enter(c, 0, SLJIT_ARGS3(W, P, P, W), 4, 3, 0);
    // Entrada: la cabecera del bucle o la vuelta de una llamada (S2 = pc). Van todas las
    // de resume_put: una que faltase volvería a la cabecera, sin acabar la vuelta.
    for (size_t i = 0; i < count; i++)
        if (is_call(ins[i].op) && ins[i].next < end &&
            !gen_fix(&g, sljit_emit_cmp(c, SLJIT_EQUAL, REG(KEEP), IMM(ins[i].next)), ins[i].next)) goto fail;
    struct sljit_jump* to_start = sljit_emit_jump(c, SLJIT_JUMP);
    g.ret_r0 = sljit_emit_label(c);
    sljit_emit_return(c, SLJIT_MOV, REG(R0));
    sljit_set_label(to_start, sljit_emit_label(c));

    bool ok = true;
    for (size_t i = 0; i < count && ok; i++) {
        JitInstr* in = &ins[i];
        labels[in->pc - start] = sljit_emit_label(c);
        if ((in->op == OP_LOAD_VAR || in->op == OP_STORE_VAR) && in->pc < bc->fast_size) {
            emit_var(&g, &bc->fast[in->pc], in);
            continue;
        }
        ok = emit_instr(&g, j, in, starts);
    }
    // El final del bucle: sigue el intérprete.
    if (ok) emit_exit(&g, end, JIT_EXIT);
    for (size_t i = 0; ok && i < g.fix_count; i++) sljit_set_label(g.fix[i].jump, labels[g.fix[i].pc - start]);
    if (ok && sljit_get_compiler_error(c) == SLJIT_SUCCESS) code = sljit_generate_code(c, 0, NULL);
fail:
    sljit_free_compiler(c);
    if (code) {
        if (j->count == j->cap) {
            size_t cap = j->cap ? j->cap * 2 : 4;
            void** nc = realloc(j->code, cap * sizeof *nc);
            if (!nc) { sljit_free_code(code, NULL); code = NULL; goto out; }
            j->code = nc;
            j->cap = cap;
        }
        j->code[j->count++] = code;
        for (size_t i = 0; i < count; i++)
            if (is_call(ins[i].op) && ins[i].next < end)
                resume_put(j, ins[i].next, code);
    }
out:
    for (size_t i = 0; ins && i < count; i++) if (ins[i].has_const) dc_release(ins[i].constant);
    free(ins);
    free(starts);
    free(labels);
    free(g.fix);
    return code;
}

// Dónde acaba el cuerpo que empieza en pc: en el primer RETURN que no se salta
// ningún salto de antes. Si detrás hay algo más (el catch de un try que acaba en
// return), eso va por el intérprete: salir del código compilado siempre vale. 0
// si no se sabe leer.
static size_t body_end(VM* vm, size_t pc) {
    size_t head = vm->bytecode->buffer->head;
    int64_t farthest = 0;
    while (pc < head) {
        JitInstr in;
        if (!decode(vm, pc, &in)) return 0;
        if (in.has_const) dc_release(in.constant);
        if (in.op == OP_ENTER) return 0;   // otra función
        if (in.target > farthest) farthest = in.target;
        if (in.op == OP_RETURN && (int64_t)in.next > farthest) return in.next;
        pc = in.next;
    }
    return 0;
}

// El código de [start, end), que lleva la cuenta en la casilla de slot_pc: lo
// compila a la vez número `threshold`. end = 0: hasta donde acabe la función.
static inline JitCode code_at(VM* vm, size_t slot_pc, uint32_t threshold, size_t start, size_t end) {
    BcStruct* bc = vm->bytecode;
    if (slot_pc >= bc->fast_size) return NULL;
    BcFast* fs = &bc->fast[slot_pc];
    if (fs->field >= 2) return (JitCode)bc->jit->code[fs->field - 2];
    if (fs->field == JIT_FAILED) return NULL;
    JitMode mode = vm_jit_mode();
    if (mode == JIT_MODE_OFF) return NULL;
    if (mode == JIT_MODE_ON && ++fs->cell < threshold) return NULL;
    if (!end) end = body_end(vm, start);
    void* code = start < end ? compile_range(vm, start, end) : NULL;
    if (!code) { fs->field = JIT_FAILED; return NULL; }
    fs->field = (uint32_t)(bc->jit->count - 1 + 2);
    return (JitCode)code;
}

JitCode vm_jit_loop(VM* vm, size_t jmp_pc, size_t start, size_t end) {
    return start < end ? code_at(vm, jmp_pc, JIT_LOOP_TURNS, start, end) : NULL;
}

JitCode vm_jit_function(VM* vm, size_t body) {
    return code_at(vm, body, JIT_CALLS, body + BC_ENTER_SIZE, 0);
}

#endif
size_t vm_jit_loops(const BcStruct* bc) {
#if VM_HAS_JIT
    return bc && bc->jit ? bc->jit->count : 0;
#else
    (void)bc;
    return 0;
#endif
}
