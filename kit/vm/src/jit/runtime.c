// Lo que el código compilado (jit.c) llama y no necesita el bucle del
// intérprete. vm_jit_step, que ejecuta una instrucción con él, está en
// engine/executor.c.
#include "jit.h"

#if VM_HAS_JIT
#include "../engine/executor_internal.h"

long vm_jit_load_var(VM* vm, BcFast* fs) { return load_var_fast(vm, fs); }
long vm_jit_store_var(VM* vm, BcFast* fs) { return store_var_fast(vm, fs); }

// Aritmética y comparaciones con números inmediatos que el código compilado
// no hace en línea (decimales, división, módulo, desborde de 48 bits): lo
// mismo que el intérprete, vm_numbers. 0 si no es el caso (va por él).
long vm_jit_numbers(VM* vm, long op) {
    if (vm->sp < 2) return 0;
    KValue r;
    if (!vm_numbers(vm->stack[vm->sp - 2], vm->stack[vm->sp - 1], (uint8_t)op, &r)) return 0;
    vm->sp--;
    vm->stack[vm->sp] = KV_NULL;
    vm->stack[vm->sp - 1] = r;
    return 1;
}

long vm_jit_pop_truthy(VM* vm) {
    KValue v = vm_pop_fast(vm);
    bool t = vm_truthy(v);
    dc_release(v);
    return t;
}

// JZ_KEEP / JNZ_KEEP: 1 si salta (la cima se queda); si no, la saca.
long vm_jit_keep(VM* vm, long on_true) {
    KValue top = vm->stack[vm->sp - 1];
    if (vm_truthy_fast(top) == (on_true != 0)) return 1;
    dc_release(vm_pop_fast(vm));
    return 0;
}

long vm_jit_run(VM* vm, JitCtx* ctx, JitCode code) {
    long r = JIT_EXIT;
    while (code && vm->pc < ctx->end) {
        ctx->next = NULL;
        r = code(vm, ctx, vm->pc);
        if (r == JIT_RETURN || ctx->budget <= 1 || !vm->running) break;
        if (ctx->base_depth != VM_NO_DEPTH && vm->call_depth <= ctx->base_depth) break;
        code = ctx->next ? ctx->next : vm_jit_resume(vm, vm->pc);
    }
    return r;
}

// CALL a una función del programa: entra en ella. 0 si no es una (un closure,
// una nativa...): la llama el intérprete.
long vm_jit_call(VM* vm, JitCtx* ctx, long argc, long next_pc) {
    if (vm->sp < (size_t)argc + 1) return 0;
    KValue func = vm->stack[vm->sp - (size_t)argc - 1];
    if (kv_type(func) != TYPE_USER_FUNCTION) return 0;
    KValue args[256];   // argc es un byte
    for (long i = argc - 1; i >= 0; i--) args[i] = vm_pop_fast(vm);
    vm_pop_fast(vm);    // func: su referencia pasa al marco
    vm->pc = (size_t)next_pc;
    if (!vm_enter_owned(vm, func, args, (size_t)argc, (size_t)next_pc)) {
        dc_release(func);
        vm_push_fast(vm, KV_NULL);
        return JIT_RETURN;
    }
    if (!vm->running || --ctx->budget == 0) return JIT_RETURN;
    ctx->next = vm_jit_function(vm, vm->pc - BC_ENTER_SIZE);
    return JIT_EXIT;
}

// RETURN de una función. 0 si es el del programa, que lo acaba el intérprete.
long vm_jit_return(VM* vm) {
    if (vm->call_depth == 0) return 0;
    vm_leave_function(vm, vm_stack_pop(vm));
    return JIT_EXIT;
}

// LOAD_FN, o LOAD_CALLEE con idx < 0.
void vm_jit_load_fn(VM* vm, long idx) {
    KValue f = idx >= 0 ? vm->functions[idx] : vm->call_depth ? vm->call_stack[vm->call_depth - 1].callee : KV_NULL;
    dc_retain(f);
    vm_push_fast(vm, f);
}

bool vm_jit_operand(VM* vm, size_t at, KValue* out, size_t* next) {
    DcBuffer b = *vm->bytecode->buffer;   // copia: solo se mueve su cursor
    if (at >= b.head) return false;
    b.tail = at + 1;
    if (!vm_read_operand(&b, (int8_t)b.buffer[at], out)) return false;
    *next = b.tail;
    return true;
}
#endif
