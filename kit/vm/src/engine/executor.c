// ============================================================================
// EJECUTOR DE INSTRUCCIONES
// ============================================================================
// El bucle de instrucciones, con computed goto. Aquí solo va lo frecuente de
// cada una; lo demás (errores, tipos mezclados, lo que aún no está en su
// casilla) está en slow_paths.c, fuera de línea.
// ============================================================================

#include "executor_internal.h"
#include "profile.h"
#include "waiter.h"
#include "jit/jit.h"

#define READ_U8(buf)  ((buf)->buffer[(buf)->tail++])

static bool execute_run(VM* vm, size_t budget, size_t end, size_t base_depth);

// Lo mismo que execute_run, de una en una, para el depurador (VmDebug).
#define DEBUG_TURN 1024
static __attribute__((noinline, cold)) bool debug_run(VM* vm, size_t budget, size_t end, size_t base_depth) {
    VmDebug* d = vm->debug;
    d->turn(vm, d);
    for (;;) {
        size_t pc = vm->pc;
        // await_call: pc ya está tras la llamada, que aún no tiene su resultado.
        if (!vm->await_call && pc < d->size && ((d->marks[pc] | VM_DEBUG_ANY) & d->watch)) d->place(vm, d);
        bool ok = execute_run(vm, 1, end, base_depth);
        // pc sin mover: un await que suspende.
        if (!ok || --budget == 0 || vm->await_call || vm->task_yield || vm->pc == pc) return ok;
        if (vm->pc >= end || vm->pc >= vm->bytecode->buffer->head ||
            (base_depth != VM_NO_DEPTH && vm->call_depth <= base_depth)) return vm->running;
        if (budget % DEBUG_TURN == 0) d->turn(vm, d);
    }
}

bool vm_execute_run(VM* vm, size_t budget, size_t end, size_t base_depth) {
    // La VM que ejecuta este hilo, para el sitio de los errores (vm_log.h).
    // vm_call anida: se guarda la de antes.
    VM* antes = kvm_current_swap(vm);
    bool (*run)(VM*, size_t, size_t, size_t) = __builtin_expect(vm->debug != NULL, 0) ? debug_run : execute_run;
    bool r = run(vm, budget, end, base_depth);
    // Un error dentro de un try paró el bucle: sigue en su catch. Cada uno
    // gasta presupuesto, para que while (true) { try {...} } deje mirar el reloj.
    while (__builtin_expect(vm->has_error, 0) && vm_error_catch(vm, base_depth)) {
        r = true;
        if (budget <= 64) break;
        budget -= 64;
        r = run(vm, budget, end, base_depth);
    }
    kvm_current_swap(antes);
    return r;
}

#if VM_HAS_JIT
// Una instrucción del código compilado que hace el intérprete. Sigue
// (JIT_CONTINUE) si acabó en next_pc sin más; JIT_EXIT si saltó a otro sitio
// (llamada, return...) y JIT_RETURN si execute_run tiene que volver.
long vm_jit_step(VM* vm, JitCtx* ctx, size_t op_pc, size_t next_pc) {
    vm->pc = op_pc;
    bool ok = execute_run(vm, 1, ctx->end, ctx->base_depth);
    // pc sin mover: un await que suspende (op_await deja pc en él).
    if (!ok || !vm->running || vm->await_call || vm->task_yield || vm->pc == op_pc) return JIT_RETURN;
    if (--ctx->budget == 0) return JIT_RETURN;
    return vm->pc == next_pc ? JIT_CONTINUE : JIT_EXIT;
}
#endif

/**
 * Ejecuta instrucciones seguidas, sin volver al que llama entre una y otra:
 * hasta `budget` instrucciones, mientras pc < end (y < head) y, si base_depth
 * no es VM_NO_DEPTH, mientras call_depth > base_depth. false si la VM se paró
 * (error, return de nivel superior o fin del bytecode al empezar).
 */
static bool execute_run(VM* vm, size_t budget, size_t end, size_t base_depth) {
    if (!vm || !vm->bytecode || !vm->bytecode->buffer) {
        if (vm) vm->running = false;
        return false;
    }
    
#if VM_HAS_JIT
    JitCode jit_code = NULL;
#endif
    DcBuffer* buf = vm->bytecode->buffer;
    if (__builtin_expect(vm->await_call, 0)) {
        // Sigue tras una llamada nativa que devolvió una espera automática
        // (daemon.wait...): el servicio ya la terminó; su resultado es el de la llamada.
        vm->await_call = false;
        vm_await_take_result(vm);
    }
    if (vm->pc >= buf->head) {
        vm->running = false;
        return false;
    }
    if (budget == 0 || vm->pc >= end || (base_depth != VM_NO_DEPTH && vm->call_depth <= base_depth))
        return vm->running;
    
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winitializer-overrides"
    // Tabla de saltos constante. Antes se rellenaba en la primera llamada con
    // un flag estático, lo que era una carrera entre workers del scheduler.
    static void* const dispatch_table[256] = {
        [0 ... 255] = &&op_unknown,
        [OP_PUSH_NULL] = &&op_push_null,
        [OP_PUSH_OBJ] = &&op_push_obj,
        [OP_POP] = &&op_pop,
        [OP_DUP2] = &&op_dup2,
        [OP_ADD] = &&op_add,
        [OP_SUB] = &&op_sub,
        [OP_MUL] = &&op_mul,
        [OP_DIV] = &&op_div,
        [OP_MOD] = &&op_mod,
        [OP_POW] = &&op_pow,
        [OP_NEG] = &&op_neg,
        [OP_NOT] = &&op_not,
        [OP_EQ] = &&op_eq,
        [OP_NEQ] = &&op_neq,
        [OP_LT] = &&op_lt,
        [OP_GT] = &&op_gt,
        [OP_LTE] = &&op_lte,
        [OP_GTE] = &&op_gte,
        [OP_LOAD_VAR] = &&op_load_var,
        [OP_STORE_VAR] = &&op_store_var,
        [OP_DECL_VAR] = &&op_decl_var,
        [OP_CALL] = &&op_call,
        [OP_MAKE_ARRAY] = &&op_make_array,
        [OP_GET_INDEX] = &&op_get_index,
        [OP_GET_INDEX_OR_NULL] = &&op_get_index,   // solo cambia fuera del arreglo
        [OP_MAKE_OBJECT] = &&op_make_object,
        [OP_SET_ITEM] = &&op_set_item,
        [OP_FOR] = &&op_for,
        [OP_ITER] = &&op_iter,
        [OP_LOAD_LOCAL] = &&op_load_local,
        [OP_STORE_LOCAL] = &&op_store_local,
        [OP_FOR_LOCAL] = &&op_for_local,
        [OP_ENTER] = &&op_enter,
        [OP_FUNCTIONS] = &&op_functions,
        [OP_LOAD_FN] = &&op_load_fn,
        [OP_JMP] = &&op_jmp,
        [OP_JZ] = &&op_jz,
        [OP_JNZ] = &&op_jnz,
        [OP_JZ_KEEP] = &&op_jz_keep,
        [OP_JNZ_KEEP] = &&op_jnz_keep,
        [OP_RETURN] = &&op_return,
        [OP_CLOSURE] = &&op_closure,
        [OP_LOAD_CALLEE] = &&op_load_callee,
        [OP_CALL_METHOD] = &&op_call_method,
        [OP_AWAIT] = &&op_await,
        [OP_CALL_SPREAD] = &&op_call_spread,
        [OP_CALL_METHOD_SPREAD] = &&op_call_method_spread,
        [OP_TRY] = &&op_try,
        [OP_END_TRY] = &&op_end_try,
        [OP_THROW] = &&op_throw,
        [OP_REST] = &&op_rest,   // lo hace vm_enter_user_function
    };
#pragma GCC diagnostic pop

    PROF_VARS;
    // Llamada en curso (OP_CALL, OP_CALL_METHOD y las de ...x comparten do_call).
    KValue call_args[256];
    KValue call_long = KV_NULL;   // argumentos de una nativa que no caben en call_args
    KValue call_func;
    uint8_t call_argc;
    // Hasta dónde se puede ejecutar sin volver a mirar el buffer: se
    // recalcula en el despacho completo (dispatch_done).
    size_t limit = end < buf->head ? end : buf->head;
    // Posicionar el tail del buffer en el PC actual
    buf->tail = vm->pc;
    
    uint8_t opcode = READ_U8(buf);
    vm->pc++;
    PROF_START();
    
    // Saltar directamente al handler usando la tabla de dispatch
    goto *dispatch_table[opcode];
    
    // ================================================================
    // STACK OPERATIONS
    // ================================================================
    
op_push_null:
    vm_stack_push(vm, KV_NULL);
    goto dispatch_fast;

op_push_obj: {
    size_t op_pc = vm->pc - 1;
    BcFast* fs = fast_slot(vm, op_pc);
    if (fs && fs->end) {
        KValue value = fs->value;
        dc_retain(value);
        vm->pc = fs->end;
        vm_stack_push(vm, value);
        goto dispatch_fast;
    }
    int8_t tipo;
    if (!dcb_read(buf, &tipo, sizeof(int8_t))) goto op_error;
    vm->pc++;
    KValue value;
    size_t value_at = buf->tail;
    if (!vm_read_operand_cached(vm, buf, tipo, &value, true)) goto op_error;
    vm->pc = buf->tail;
    // Si la constante quedó en la caché, la próxima vez no se decodifica nada.
    fs = fast_slot(vm, op_pc);
    if (fs && value_at < vm->bytecode->operands_size && vm->bytecode->operands[value_at].end) {
        fs->value = value;
        dc_retain(value);
        fs->end = (uint32_t)vm->pc;
    }
    vm_stack_push(vm, value);
    goto dispatch_fast;
}

op_pop: {
    KValue value = vm_stack_pop(vm);
    dc_release(value);
    goto dispatch_fast;
}

op_dup2: {
    // Para a[i] += v: contenedor y clave se usan para leer y para guardar.
    KValue b = vm_stack_pop(vm);
    KValue a = vm_stack_pop(vm);
    dc_retain(a);
    dc_retain(b);
    vm_stack_push(vm, a);
    vm_stack_push(vm, b);
    vm_stack_push(vm, a);
    vm_stack_push(vm, b);
    goto dispatch_fast;
}

    // ================================================================
    // ARITHMETIC OPERATIONS (números inmediatos: sin objetos)
    // ================================================================

    // Dos números inmediatos, aquí; lo demás, en SLOW (que suelta a y b).
#define ARITH(OPCODE, SLOW)                                                    \
    {                                                                          \
        KValue b = vm_stack_pop(vm);                                           \
        KValue a = vm_stack_pop(vm);                                           \
        KValue r;                                                              \
        if (!vm_numbers(a, b, OPCODE, &r)) r = SLOW;                           \
        vm_stack_push(vm, r);                                                  \
        goto dispatch_fast;                                                    \
    }

op_add: ARITH(OP_ADD, vm_add_slow(a, b))
op_sub: ARITH(OP_SUB, vm_arith_slow(a, b, OP_SUB))
op_mul: ARITH(OP_MUL, vm_arith_slow(a, b, OP_MUL))
op_div: ARITH(OP_DIV, vm_arith_slow(a, b, OP_DIV))
op_mod: ARITH(OP_MOD, vm_mod_slow(vm, a, b))
op_pow: ARITH(OP_POW, vm_pow_slow(a, b))

op_neg: {
    // Negación unaria: Pop a, Push (-a)
    KValue a = vm_stack_pop(vm);
    if (!kv_is_null(a)) {
        KValue result;
        if (kv_is_int(a) && kv_to_int64(a) != INT64_MIN) result = kv_int(-kv_to_int64(a));
        else result = kv_double(-kv_to_number(a));
        LOG_DEBUG("[%04zu] NEG = %.2f", vm->pc - 1, kv_to_number(result));
        vm_stack_push(vm, result);
    } else {
        vm_stack_push(vm, KV_NULL);
    }
    dc_release(a);
    goto dispatch_fast;
}

op_await: {
    // `await x`: el resultado de un waiter cuando termine; otro valor, igual.
    if (vm->sp == 0) goto op_error;
    KValue awaited = vm->stack[vm->sp - 1];
    if (!waiter_is_waiter(awaited)) goto dispatch_fast;
    // Desde el scheduler: la VM se suspende y suelta el worker. El servicio
    // de esperas la marca lista al terminar el waiter y este AWAIT se vuelve
    // a ejecutar (el waiter sigue en la pila). En una tarea (vm_call_task),
    // la función se para y quien la llamó la sigue más tarde. Si no (una
    // sola VM con vm_run, una llamada anidada desde código nativo), se
    // espera aquí, bloqueando el hilo sin gastar CPU (vm_await_take_result).
    if (!waiter_is_done(awaited) && vm_await_pause(vm, awaited, base_depth)) {
        vm->pc--;
        PROF_END(opcode);
        PROF_LEAVE();
        return vm->running;
    }
    vm_await_take_result(vm);
    goto dispatch_fast;
}

op_not: {
    // NOT lógico: Pop a, Push (!a). Antes false contaba como verdadero.
    KValue a = vm_stack_pop(vm);
    bool truthy = vm_truthy(a);
    vm_stack_push(vm, vm_bool(!truthy));
    dc_release(a);
    goto dispatch_fast;
}

    // ================================================================
    // COMPARISON OPERATIONS
    // ================================================================

op_eq: {
    KValue b = vm_stack_pop(vm);
    KValue a = vm_stack_pop(vm);
    // null solo es igual a null (x == undefined funciona)
    bool r = (kv_is_null(a) || kv_is_null(b)) ? (kv_is_null(a) && kv_is_null(b))
                                                : vm_values_equal(a, b);
    vm_stack_push(vm, vm_bool(r));
    dc_release(a);
    dc_release(b);
    goto dispatch_fast;
}

op_neq: {
    KValue b = vm_stack_pop(vm);
    KValue a = vm_stack_pop(vm);
    bool r = (kv_is_null(a) || kv_is_null(b)) ? !(kv_is_null(a) && kv_is_null(b))
                                                : !vm_values_equal(a, b);
    vm_stack_push(vm, vm_bool(r));
    dc_release(a);
    dc_release(b);
    goto dispatch_fast;
}


op_lt:  ARITH(OP_LT,  vm_compare_slow(a, b, OP_LT))
op_gt:  ARITH(OP_GT,  vm_compare_slow(a, b, OP_GT))
op_lte: ARITH(OP_LTE, vm_compare_slow(a, b, OP_LTE))
op_gte: ARITH(OP_GTE, vm_compare_slow(a, b, OP_GTE))

    // ================================================================
    // VARIABLE OPERATIONS
    // ================================================================

op_load_var: {
    size_t op_pc = vm->pc - 1;
    if (load_var_fast(vm, fast_slot(vm, op_pc)) || vm_load_var_slow(vm, op_pc)) goto dispatch_fast;
    goto op_error;
}

op_store_var: {
    size_t op_pc = vm->pc - 1;
    if (store_var_fast(vm, fast_slot(vm, op_pc)) || vm_store_var_slow(vm, op_pc)) goto dispatch_fast;
    goto op_error;
}

op_decl_var: {
    // `var x = v` otra vez (p. ej. dentro de un bucle): si x ya está en el
    // ámbito actual, el valor cambia en su celda, como STORE_VAR. Sin tabla de
    // locales (context null), DECL_VAR la crea: entonces el primer ámbito no
    // es el de la celda.
    size_t op_pc = vm->pc - 1;
    if (!kv_is_null(vm->context) && store_var_fast(vm, fast_slot(vm, op_pc))) goto dispatch_fast;
    if (!vm_decl_var_slow(vm, op_pc)) goto op_error;
    goto dispatch_done;
}

op_make_array:
    if (!vm_make_array(vm)) goto op_error;
    goto dispatch_fast;

op_make_object:
    if (!vm_make_object(vm)) goto op_error;
    goto dispatch_fast;

op_set_item: {
    // a[i] = v (i puede ser len: añade al final) y o.campo = v. El
    // contenedor cambia en su sitio: quien tenga el mismo arreglo u objeto lo ve.
    // Rápido: arreglo[entero] dentro de rango, o al final si cabe sin crecer
    // (como GET_INDEX: una sola búsqueda en la arena; antes dc_is_array,
    // dc_array_len y dc_array_set la buscaban cada uno, ~61 ns). Un arreglo
    // congelado o compartido va por el camino de siempre.
    if (__builtin_expect(vm->sp >= 3, 1)) {
        KValue key = vm->stack[vm->sp - 2];
        KValue container = vm->stack[vm->sp - 3];
        Pool* pool; SlotMeta* meta; uint64_t st;
        if (kv_is_int(key) && dc_is_array(container) && dc__validate(container, &pool, &meta, &st) &&
            !(DC_ST_FLAGS(st) & (SLOT_FROZEN | SLOT_SHARED))) {
            DcArray* a = (DcArray*)(dc__slot(pool, kv_handle_index(container)) + 8);
            int64_t i = kv_to_int64(key);
            if (i >= 0 && (i < (int64_t)a->length || (i == (int64_t)a->length && a->length < a->capacity))) {
                KValue value = vm->stack[vm->sp - 1];   // su referencia pasa al arreglo
                vm->sp -= 3;                            // el índice es un entero: sin referencia
                if (i < (int64_t)a->length) {
                    KValue old = a->items[i];
                    a->items[i] = value;
                    dc_release(old);
                } else {
                    a->items[a->length++] = value;
                }
                vm->state_version++;
                dc_release(container);
                goto dispatch_fast;
            }
        }
    }
    KValue value = vm_stack_pop(vm);
    KValue key = vm_stack_pop(vm);
    KValue container = vm_stack_pop(vm);
    BcFast* fs = fast_slot(vm, vm->pc - 1);
    if (fs && fs->field && kv__identical(fs->value, key)) {
        // o.k = v con el mismo objeto y la misma clave que la última vez.
        KValue* cell = fast_field_get(vm, fs, container);
        if (cell) {
            KValue old = *cell;
            *cell = value;   // la referencia del stack pasa al objeto
            dc_release(old);
            vm->state_version++;
            dc_release(key);
            dc_release(container);
            goto dispatch_fast;
        }
    }
    vm_set_item_slow(vm, fs, container, key, value);
    goto dispatch_fast;
}

op_get_index: {
    // Rápido: arreglo[entero] dentro de rango, lo más común en los bucles
    // (a[i]). Una sola búsqueda en la arena y el elemento directo; antes
    // dc_is_dict, dc_array_len y dc_array_get la buscaban cada uno (~41 ns).
    if (__builtin_expect(vm->sp >= 2, 1)) {
        KValue idx = vm->stack[vm->sp - 1];
        KValue arr = vm->stack[vm->sp - 2];
        if (kv_is_int(idx) && dc_is_array(arr)) {
            DcArray* a = arena_get_unchecked(arr);
            int64_t i = kv_to_int64(idx);
            if (a && i >= 0 && i < (int64_t)a->length) {
                KValue element = a->items[i];
                dc_retain(element);
                vm->sp -= 2;              // el índice es un entero: sin referencia
                dc_release(arr);
                vm->stack[vm->sp++] = element;
                goto dispatch_fast;
            }
        }
    }
    KValue index = vm_stack_pop(vm);   // la cima es el índice
    KValue container = vm_stack_pop(vm);
    vm_stack_push(vm, vm_get_index_slow(vm, container, index, opcode == OP_GET_INDEX_OR_NULL));
    goto dispatch_fast;
}

op_for: {
    int8_t tipo;
    if (!dcb_read(buf, &tipo, sizeof(int8_t))) goto op_error;
    KValue name;
    bool name_owned;
    if (!read_operand_ref(vm, buf, tipo, &name, &name_owned)) goto op_error;
    bc_jump_t exit_offset;
    if (!dcb_read(buf, &exit_offset, BC_JUMP_SIZE)) { if (name_owned) dc_release(name); goto op_error; }
    vm->pc = buf->tail;

    // Stack: [array][índice]; se quedan ahí mientras dura el bucle.
    if (vm->sp < 2) { if (name_owned) dc_release(name); goto op_error; }
    KValue array = vm->stack[vm->sp - 2];
    KValue index = vm->stack[vm->sp - 1];
    int64_t i = kv_is_int(index) ? kv_to_int64(index) : 0;
    if (!dc_is_array(array) || i >= (int64_t)dc_array_len(array)) {
        LOG_DEBUG("[%04zu] FOR fin", vm->pc);
        vm->pc += exit_offset;
    } else {
        const char* var_name = dc_is_string(name) ? dc_string_chars(name) : "";
        dc_dict_put(vm_scope(vm), var_name, dc_array_get(array, (uint32_t)i));
        KValue globals = kv_is_null(vm->globals) ? vm->context : vm->globals;
        if (kv__identical(vm->context, globals)) vm->state_version++;
        vm->stack[vm->sp - 1] = kv_int(i + 1);   // inmediato: sin refcount
        LOG_DEBUG("[%04zu] FOR [%s] #%lld", vm->pc, var_name, (long long)i);
    }
    if (name_owned) dc_release(name);
    goto dispatch_done;
}

op_load_local: {
    uint16_t idx;
    memcpy(&idx, buf->buffer + buf->tail, sizeof idx);
    buf->tail += sizeof idx;
    vm->pc = buf->tail;
    KValue* slot = vm_local_slot(vm, idx);
    if (!slot) {
        VM_ERROR(vm->pc - 3, "LOAD_LOCAL %u: no local in this scope", idx);
        goto op_error;
    }
    dc_retain(*slot);
    vm_stack_push(vm, *slot);
    goto dispatch_fast;
}

op_store_local: {
    uint16_t idx;
    memcpy(&idx, buf->buffer + buf->tail, sizeof idx);
    buf->tail += sizeof idx;
    vm->pc = buf->tail;
    KValue* slot = vm_local_slot(vm, idx);
    KValue value = vm_stack_pop(vm);
    if (!slot) {
        dc_release(value);
        VM_ERROR(vm->pc - 3, "STORE_LOCAL %u: no local in this scope", idx);
        goto op_error;
    }
    KValue old = *slot;
    *slot = value;   // la referencia del stack pasa a la local
    dc_release(old);
    goto dispatch_fast;
}

op_for_local: {
    uint16_t idx;
    memcpy(&idx, buf->buffer + buf->tail, sizeof idx);
    buf->tail += sizeof idx;
    bc_jump_t exit_offset;
    if (!dcb_read(buf, &exit_offset, BC_JUMP_SIZE)) goto op_error;
    vm->pc = buf->tail;
    KValue* slot = vm_local_slot(vm, idx);
    if (!slot || vm->sp < 2) goto op_error;
    KValue array = vm->stack[vm->sp - 2];
    KValue index = vm->stack[vm->sp - 1];
    int64_t i = kv_is_int(index) ? kv_to_int64(index) : 0;
    if (!dc_is_array(array) || i >= (int64_t)dc_array_len(array)) {
        vm->pc += exit_offset;
    } else {
        KValue item = dc_array_get(array, (uint32_t)i);
        dc_retain(item);
        KValue old = *slot;
        *slot = item;
        dc_release(old);
        vm->stack[vm->sp - 1] = kv_int(i + 1);   // inmediato: sin refcount
    }
    goto dispatch_fast;
}

op_rest:
    goto dispatch_fast;

op_functions:
    if (!vm_add_functions(vm)) goto op_error;
    goto dispatch_done;

op_load_fn: {
    uint16_t idx;
    memcpy(&idx, buf->buffer + buf->tail, sizeof idx);
    buf->tail += sizeof idx;
    vm->pc = buf->tail;
    if (idx >= vm->function_count) {
        VM_ERROR(vm->pc - 3, "LOAD_FN %u: there is no such function", idx);
        goto op_error;
    }
    KValue fn = vm->functions[idx];
    dc_retain(fn);
    vm_stack_push(vm, fn);
    goto dispatch_fast;
}

op_iter: {
    vm->pc = buf->tail;
    KValue value = vm_stack_pop(vm);
    vm_stack_push(vm, dc_is_array(value) ? value : vm_iter_items(vm, value));
    goto dispatch_done;
}

op_enter: {
    // Normalmente la salta vm_enter_user_function; aquí no hace nada.
    buf->tail += sizeof(uint16_t);
    vm->pc = buf->tail;
    goto dispatch_fast;
}

    // ================================================================
    // CONTROL FLOW
    // ================================================================

op_call: {
    if (!dcb_read(buf, &call_argc, sizeof(uint8_t))) goto op_error;
    vm->pc = buf->tail;

    // Stack: [función][arg0]...[argN-1] (la función se carga antes que los
    // argumentos, para que una ruta que sale del stack se resuelva bien).
    for (int i = call_argc - 1; i >= 0; i--) call_args[i] = vm_stack_pop(vm);
    call_func = vm_stack_pop(vm);
    goto do_call;
}

op_call_method: {
    // o.nombre(args): [objeto][arg0]...[argN-1]. Arreglos, textos y números
    // tienen sus métodos (map, split, toFixed...); si no, es el campo.
    int8_t tipo;
    if (!dcb_read(buf, &tipo, sizeof(int8_t))) goto op_error;
    KValue name;
    bool name_owned;
    if (!read_operand_ref(vm, buf, tipo, &name, &name_owned)) goto op_error;
    if (!dcb_read(buf, &call_argc, sizeof(uint8_t)) || !dc_is_string(name)) {
        if (name_owned) dc_release(name);
        goto op_error;
    }
    vm->pc = buf->tail;
    for (int i = call_argc - 1; i >= 0; i--) call_args[i] = vm_stack_pop(vm);
    KValue self = vm_stack_pop(vm);
    KValue result;
    bool done = call_method(vm, self, name, call_args, call_argc, &result, &call_func);
    if (name_owned) dc_release(name);
    if (done) {
        for (int i = 0; i < call_argc; i++) dc_release(call_args[i]);
        vm_stack_push(vm, result);
        goto dispatch_done;
    }
    goto do_call;
}

op_call_spread:
op_call_method_spread: {
    // f(a, ...b) y o.f(a, ...b): como OP_CALL y OP_CALL_METHOD, con los
    // arreglos marcados en el mapa abiertos en sus elementos.
    KValue func, many;
    uint8_t argc;
    SpreadCall next = vm_spread_args(vm, opcode == OP_CALL_METHOD_SPREAD, call_args, &argc, &many, &func);
    if (next == SPREAD_BAD) goto op_error;
    if (next == SPREAD_DONE) goto dispatch_done;
    call_argc = argc;
    call_func = func;
    call_long = many;
    goto do_call;
}

op_closure:
    if (!vm_make_closure(vm)) goto op_error;
    goto dispatch_fast;

op_load_callee: {
    vm->pc = buf->tail;
    KValue callee = vm->call_depth ? vm->call_stack[vm->call_depth - 1].callee : KV_NULL;
    dc_retain(callee);
    vm_stack_push(vm, callee);
    goto dispatch_fast;
}

do_call: {
    uint8_t argc = call_argc;
    KValue* args = call_args;
    KValue func = call_func;

    if (kv_type(func) == TYPE_USER_FUNCTION || !kv_is_null(vm_closure_function(func))) {
        // Se queda con los argumentos y con la función.
        if (!vm_enter_owned(vm, func, args, argc, vm->pc)) {
            dc_release(func);
            vm_stack_push(vm, KV_NULL);
            goto dispatch_done;
        }
#if VM_HAS_JIT
        if (budget > 1 && vm->running && (jit_code = vm_jit_function(vm, vm->pc - BC_ENTER_SIZE))) goto run_jit;
#endif
        goto dispatch_done;
    }

    if (!vm_is_native(func)) {
        vm_not_callable(vm, func, opcode == OP_CALL && argc == 0);
        for (int i = 0; i < argc; i++) dc_release(args[i]);
        dc_release(func);
        vm_stack_push(vm, KV_NULL);
        goto dispatch_done;
    }

    KValue args_array = call_long;   // f(...muchos): ya están en un arreglo
    call_long = KV_NULL;
    if (__builtin_expect(kv_is_null(args_array), 1)) {
        args_array = dc_array_new(argc);
        for (int i = 0; i < argc; i++) {
            dc_array_push(args_array, args[i]);
            dc_release(args[i]);
        }
    }
    KValue result = vm_call_native(vm, func, args_array);
    dc_release(args_array);
    dc_release(func);
    vm_stack_push(vm, result);
    if (__builtin_expect(kv_type(result) == TYPE_WAITER, 0) && waiter_is_auto(result) && !vm->has_error) {
        // Espera automática (daemon.wait...): el script recibe el resultado.
        // En el scheduler la VM se suspende ya pasada la llamada y, al
        // seguir, vm_execute_run cambia el waiter por su resultado.
        if (!waiter_is_done(result) && vm_await_pause(vm, result, base_depth)) {
            vm->await_call = true;
            PROF_END(opcode);
            PROF_LEAVE();
            return vm->running;
        }
        vm_await_take_result(vm);
    }
    goto dispatch_done;
}

op_jmp: {
    bc_jump_t offset;
    if (!read_jump(vm, buf, &offset)) goto op_error;
    vm->pc += offset;
#if VM_HAS_JIT
    if (offset < 0) {
        // Salto hacia atrás: el bucle [destino, aquí] puede ir en código
        // máquina (src/jit/jit.c). El código usa el mismo estado.
        size_t jmp_end = vm->pc - offset;
        JitCode code = jmp_end <= limit ? vm_jit_loop(vm, jmp_end - 1 - BC_JUMP_SIZE, vm->pc, jmp_end) : NULL;
        if (code) {
            jit_code = code;
            goto run_jit;
        }
    }
#endif
    goto dispatch_fast;
}

op_jz: {
    bc_jump_t offset;
    if (!read_jump(vm, buf, &offset)) goto op_error;
    KValue cond = vm_stack_pop(vm);
    // Falsos: null, false, 0 y "" (los mismos que con !, vm_truthy). Una
    // comparación da un booleano: ese caso va sin llamar a vm_truthy.
    bool jump = !vm_truthy_fast(cond);
    if (jump) vm->pc += offset;
    dc_release(cond);
    goto dispatch_fast;
}

op_jnz: {
    bc_jump_t offset;
    if (!read_jump(vm, buf, &offset)) goto op_error;
    KValue cond = vm_stack_pop(vm);
    if (vm_truthy_fast(cond)) vm->pc += offset;
    dc_release(cond);
    goto dispatch_fast;
}

// a && b / a || b: el resultado es un operando, como en JavaScript. Si a decide
// (falso con &&, verdadero con ||) se salta b y a queda en la pila; si no, se
// saca a y b es el resultado.
op_jz_keep:
op_jnz_keep: {
    bool on_true = opcode == OP_JNZ_KEEP;
    bc_jump_t offset;
    if (vm->sp == 0 || !read_jump(vm, buf, &offset)) goto op_error;
    KValue top = vm->stack[vm->sp - 1];
    bool truthy = vm_truthy_fast(top);
    if (truthy == on_true) vm->pc += offset;
    else dc_release(vm_stack_pop(vm));
    goto dispatch_fast;
}

op_try: {
    // Hasta su END_TRY, un error sigue en `offset` con el error en la cima.
    bc_jump_t offset;
    if (!read_jump(vm, buf, &offset)) goto op_error;
    if (!vm_try_push(vm, vm->pc + offset)) goto op_error;
    goto dispatch_fast;
}

op_end_try:
    if (vm->try_count > 0) vm->try_count--;
    goto dispatch_fast;

op_throw: {
    KValue value = vm_stack_pop(vm);
    vm_throw(vm, vm->pc - 1, value);
    dc_release(value);
    goto dispatch_fast;   // running es false: sale
}

op_return: {
    KValue result = vm_stack_pop(vm);   // el valor de return (null si no hay)
    if (vm->call_depth == 0) {
        // return fuera de una función: termina el programa.
        dc_release(result);
        vm->running = false;
        goto dispatch_done;
    }
    vm_leave_function(vm, result);
#if VM_HAS_JIT
    if (vm->bytecode->jit && vm->running && budget > 1 &&
        (base_depth == VM_NO_DEPTH || vm->call_depth > base_depth) &&
        (jit_code = vm_jit_resume(vm, vm->pc))) goto run_jit;   // vuelve a código compilado, tras su CALL
#endif
    goto dispatch_done;
}

    // ================================================================
    // ERROR HANDLING
    // ================================================================

op_unknown:
    LOG_ERROR("Unknown opcode: 0x%02X at pc=%zu", opcode, vm->pc - 1);
    goto op_error;

op_error:
    vm_error_fatal(vm);   // esto no se captura: el bytecode está mal
    vm->failed = true;
    vm->running = false;
    PROF_LEAVE();
    return false;

#if VM_HAS_JIT
run_jit: {
    // Código máquina desde vm->pc: un bucle, una función o la vuelta a uno de ellos.
    JitCtx ctx = { .budget = budget, .end = end, .base_depth = base_depth };
    long r = vm_jit_run(vm, &ctx, jit_code);
    budget = ctx.budget;
    if (r == JIT_RETURN || budget == 0) { PROF_END(opcode); PROF_LEAVE(); return vm->running; }
    goto dispatch_done;
}
#endif

dispatch_done:
    // Despacho completo, tras instrucciones que pueden ejecutar código
    // nativo (CALL: vm_call puede mover pc y tail, la shell añadir bytecode)
    // o cambiar de marco (RETURN baja de base_depth).
    PROF_END(opcode);
    if (!vm->running || --budget == 0) { PROF_LEAVE(); return vm->running; }
    buf = vm->bytecode->buffer;
    limit = end < buf->head ? end : buf->head;
    if (vm->pc >= limit) { PROF_LEAVE(); return vm->running; }
    if (base_depth != VM_NO_DEPTH && vm->call_depth <= base_depth) { PROF_LEAVE(); return vm->running; }
    goto dispatch_next;

dispatch_fast:
    // Despacho rápido, tras instrucciones que no ejecutan código nativo ni
    // cambian de marco: el buffer, el límite y la profundidad siguen igual.
    PROF_END(opcode);
    if (__builtin_expect(!vm->running || --budget == 0 || vm->pc >= limit, 0)) {
        PROF_LEAVE();
        return vm->running;
    }
dispatch_next:
    opcode = buf->buffer[vm->pc];
    buf->tail = ++vm->pc;
    PROF_START();
    goto *dispatch_table[opcode];
}
