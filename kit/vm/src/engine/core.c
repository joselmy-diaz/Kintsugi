// ============================================================================
// NÚCLEO DE LA VM: la pila, crear y destruir una VM, sus globales
// ============================================================================

#include "VMInstruction.h"
#include "bytecode.h"
#include "small_object.h"
#include "jit/jit.h"
#include "scheduler.h"
#include "logging.h"
#include "waiter.h"
#include "kintsugi_plugin_api.h"
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

// ============================================================================
// GESTIÓN DE STACK DINÁMICO (cada slot guarda una referencia)
// ============================================================================

static bool vm_stack_grow(VM* vm) {
    if (vm->stack_capacity >= VM_STACK_MAX) {
        LOG_ERROR("Stack reached its maximum size: %d", VM_STACK_MAX);
        return false;
    }
    size_t new_capacity = vm->stack_capacity * 2;
    if (new_capacity > VM_STACK_MAX) new_capacity = VM_STACK_MAX;
    KValue* new_stack = realloc(vm->stack, new_capacity * sizeof(KValue));
    if (!new_stack) {
        LOG_ERROR("Could not grow the stack from %zu to %zu", vm->stack_capacity, new_capacity);
        return false;
    }
    for (size_t i = vm->stack_capacity; i < new_capacity; i++) new_stack[i] = KV_NULL;
    LOG_DEBUG("Stack expandido: %zu -> %zu", vm->stack_capacity, new_capacity);
    vm->stack = new_stack;
    vm->stack_capacity = new_capacity;
    return true;
}

void vm_stack_push(VM* vm, KValue value) {
    if (!vm) { dc_release(value); return; }
    if (vm->sp >= vm->stack_capacity && !vm_stack_grow(vm)) {
        SCRIPT_ERROR("Stack overflow - HALTING VM");
        vm->running = false;
        dc_release(value);
        return;
    }
    vm->stack[vm->sp++] = value;
}

KValue vm_stack_pop(VM* vm) {
    if (!vm || vm->sp == 0) {
        LOG_WARN("Pop on an empty stack");
        return KV_NULL;
    }
    KValue value = vm->stack[--vm->sp];
    vm->stack[vm->sp] = KV_NULL;
    return value;
}

// ============================================================================
// CREACIÓN Y DESTRUCCIÓN DE VM
// ============================================================================

// La VM vive en la arena (TYPE_VM): el
// scheduler la mueve entre hilos. Lo de dentro lo libera freeVm.
static pthread_once_t vm_type_once = PTHREAD_ONCE_INIT;
static void vm_type_register(void) {
    dc_init();
    // Las VMs todavía no tienen heap propio (vm->heap, plan 4.6): el scheduler
    // las mueve entre hilos y sus objetos se crean en el heap de cada worker.
    // Hasta entonces la comprobación de dueño queda apagada en la VM (antes lo
    // hacía el puente kcore).
    dc_set_owner_checks(false);
    if (!dc_type_is_registered(TYPE_VM))
        dc_type_register(TYPE_VM, sizeof(VM), NULL, NULL, "vm");
}

VM* vm_alloc(void) {
    pthread_once(&vm_type_once, vm_type_register);
    VM* vm = NULL;
    KValue h = arena_alloc(TYPE_VM, (void**)&vm);   // a ceros
    if (kv_is_null(h)) return NULL;
    vm->awaited = KV_NULL;   // KV_NULL no es necesariamente el 0
    vm->error = KV_NULL;
    vm->task_base = VM_NO_DEPTH;
    return vm;
}

void vm_dealloc(VM* vm) {
    if (!vm) return;
    free(vm->call_stack);
    free(vm->tries);
    vm->call_stack = NULL;
    vm->tries = NULL;
    dc_release(dc__self_of(vm));
}

static VM* create_vm(const char* name, const char* file, bool dir, bool in_root);

VM* createVm(const char* name, const char* file, bool dir) {
    return create_vm(name, file, dir, true);
}

VM* vm_create_detached(const char* name) {
    VM* vm = create_vm(name, "<parallel>", true, false);   // dir: sin archivo que cargar
    if (vm) vm->type = TYPE_VM;
    return vm;
}

static VM* create_vm(const char* name, const char* file, bool dir, bool in_root) {
    VM* vm = vm_alloc();
    if (!vm) return NULL;
    
    vm->type = dir ? TYPE_VMD : TYPE_VM;
    vm->file = strdup(file);
    if (!vm->file) {
        vm_dealloc(vm);
        return NULL;
    }
    
    // Inicializar stack dinámico
    vm->stack_capacity = VM_STACK_INITIAL;
        vm->stack = malloc(vm->stack_capacity * sizeof(KValue));
    if (!vm->stack) {
        free(vm->file);
        vm_dealloc(vm);
        return NULL;
    }
    for (size_t i = 0; i < vm->stack_capacity; i++) vm->stack[i] = KV_NULL;
    
    vm->sp = 0;
    vm->pc = 0;
    
    // Estado inicial
    vm->running = true;
    vm->pending_waiters = 0;
    vm->wait_reason[0] = '\0';
    atomic_init(&vm->awaiting, 0);
    vm->awaited = KV_NULL;
    vm->can_suspend = false;
    vm->await_call = false;
    vm->task_base = VM_NO_DEPTH;
    vm->task_yield = false;
    atomic_init(&vm->end_waiting, false);
    atomic_init(&vm->stop_requested, false);
    vm->deadline_ms = 0;
    vm->bytecode = NULL;

    // Crear contexto (tabla hash para variables)
        // El contexto vive en root (inmortal) y la VM guarda su propia referencia.
    KValue context = dc_table_new(64);
    if (!name) name = "vm";
    // Sin root (una VM de un worker, vm_create_detached): su contexto es suyo
    // y se libera con ella.
    if (in_root) vm_root_put(name, context);
    vm->context = context;
    dc_retain(context);   // una referencia para context y otra para globals
    vm->globals = context;   // al empezar, el ámbito actual son las globales

    // Cargar programa si no es directorio
    if (!dir) {
        const char* ext = strrchr(file, '.');
        
        if (ext && strcmp(ext, ".kbc") == 0) {
            LOG_DEBUG("Loading bytecode: %s", file);
            
            vm->bytecode = deserializeBc(file);
            if (!vm->bytecode) {
                LOG_ERROR("Error al cargar bytecode: %s", file);
                free(vm->stack);
                free((char*)vm->file);
                vm_dealloc(vm);
                return NULL;
            }
            
            vm->pc = 0;
        }
    }
    return vm;
}

static void freeVm(VM* vm) {
    if (!vm) return;
    // Esperas: que el servicio deje de escribir en esta VM y suelte las suyas.
    if (!kv_is_null(vm->awaited)) {
        waiter_await_abandon(vm->awaited, vm);
        dc_release(vm->awaited);
        vm->awaited = KV_NULL;
    }
    waiter_cancel_owner(vm, 2000);
    
    // Los marcos que quedan (exit() dentro de una función) antes que el stack:
    // al salir de cada uno se sacan sus valores de él.
    while (vm->call_depth > 0) vm_leave_function(vm, KV_NULL);
    vm_error_reset(vm);

    // Liberar stack
    if (vm->stack) {
        for (size_t i = 0; i < vm->sp; i++) {
            dc_release(vm->stack[i]);
            vm->stack[i] = KV_NULL;
        }
        free(vm->stack);
        vm->stack = NULL;
    }
    free(vm->locals);
    vm->locals = NULL;
    vm->locals_top = vm->locals_cap = 0;
    vm_release_functions(vm);
    dc_release(vm->context);   // root conserva el contexto (inmortal)
    vm->context = KV_NULL;
    dc_release(vm->globals);
    vm->globals = KV_NULL;
    
    if (vm->file) {
        free((char*)vm->file);
        vm->file = NULL;
    }
    
    if (vm->bytecode) {
        freeBcStruct(vm->bytecode);
        vm->bytecode = NULL;
    }
    
    vm_dealloc(vm);
}

void vm_destroy(VM* vm) { freeVm(vm); }

// ============================================================================
// BUCLE PRINCIPAL DE EJECUCIÓN
// ============================================================================

// Instrucciones entre dos miradas al recolector de ciclos (docs/implementation/ciclos.md).
#define RUN_BUDGET 65536

void vm_collect_enable(void) {
    const char* every = getenv("KINTSUGI_COLLECT_EVERY");
    dc_collect_enable(every ? strtoul(every, NULL, 10) : 0);
}

void vm_run(VM* vm) {
    if (!vm || !vm->bytecode || !vm->bytecode->buffer) {
        LOG_ERROR("VM not initialized or without bytecode");
        return;
    }
    
    vm->running = true;
    vm->pc = 0;
    
    DcBuffer* buffer = vm->bytecode->buffer;
    
    // Cada instrucción deja el stack balanceado (las expresiones sueltas
    // hacen POP), así que ya no hace falta compactar los null.
    while (vm->running && vm->pc < buffer->head) {
        if (!vm_execute_run(vm, RUN_BUDGET, SIZE_MAX, VM_NO_DEPTH)) break;
        dc_collect_check();
    }
    
    // Los waiters que queden los cancela quien la ejecuta (vm_runner) o
    // vm_destroy: nadie podrá leer su resultado.
}

VmStepResult vm_step(VM* vm, size_t quantum) {
    if (!vm || !vm->bytecode || !vm->bytecode->buffer) return VM_STEP_HALTED;
    DcBuffer* buffer = vm->bytecode->buffer;
    if (!vm->running || vm->pc >= buffer->head) {
        vm->running = false;
    } else {
        // Aquí `await` puede suspender la VM: el worker queda libre.
        vm->can_suspend = true;
        bool ok = vm_execute_run(vm, quantum, SIZE_MAX, VM_NO_DEPTH);
        vm->can_suspend = false;
        if (!ok) vm->running = false;
        else if (atomic_load(&vm->awaiting)) return VM_STEP_WAITING;
        else if (vm->pc >= buffer->head) vm->running = false;
    }
    if (vm->running && vm->pc < buffer->head) return VM_STEP_RUNNING;
    // exit(): termina ya, sin esperar a sus waiters (se cancelan al destruirla).
    if (vm->exit_requested) return VM_STEP_HALTED;
    // Sin más instrucciones: si quedan waiters pendientes, la VM espera.
    if (vm->pending_waiters > 0 && waiter_has_pending()) {
        atomic_store(&vm->end_waiting, true);
        return VM_STEP_WAITING;
    }
    return VM_STEP_HALTED;
}

// ============================================================================
// LLAMADAS A FUNCIONES Y ÁMBITOS
// ============================================================================

static KValue vm_globals_of(VM* vm) {
    return kv_is_null(vm->globals) ? vm->context : vm->globals;
}

bool vm_global_has(VM* vm, const char* name) {
    if (!vm || !name) return false;
    KValue globals = vm_globals_of(vm);
    return dc_is_dict(globals) && dc_dict_has(globals, name);
}

KValue vm_global_get(VM* vm, const char* name) {
    if (!vm || !name) return KV_NULL;
    KValue globals = vm_globals_of(vm);
    return dc_is_dict(globals) ? dc_dict_get(globals, name) : KV_NULL;
}

void vm_state_changed(VM* vm) {
    if (vm) vm->state_version++;
}

void vm_global_set(VM* vm, const char* name, KValue value) {
    if (!vm || !name) return;
    KValue globals = vm_globals_of(vm);
    if (!dc_is_dict(globals)) return;
    dc_dict_put(globals, name, value);
    vm->state_version++;
}

bool vm_frames_reserve(VM* vm, size_t extra) {
    size_t need = vm->call_depth + extra;
    if (need <= vm->call_cap) return true;
    if (need > VM_CALL_STACK_MAX) return false;
    size_t cap = vm->call_cap ? vm->call_cap * 2 : 64;
    while (cap < need) cap *= 2;
    if (cap > VM_CALL_STACK_MAX) cap = VM_CALL_STACK_MAX;
    CallFrame* grown = realloc(vm->call_stack, cap * sizeof *grown);
    if (!grown) return false;
    vm->call_stack = grown;
    vm->call_cap = cap;
    return true;
}

// Sitio para `extra` locales más.
static __attribute__((noinline)) bool locals_grow(VM* vm, size_t extra) {
    size_t cap = vm->locals_cap ? vm->locals_cap * 2 : 256;
    while (cap < vm->locals_top + extra) cap *= 2;
    KValue* grown = realloc(vm->locals, cap * sizeof *grown);
    if (!grown) return false;
    vm->locals = grown;
    vm->locals_cap = cap;
    return true;
}

// function f(a, ...b): los argumentos desde `first` pasan a un arreglo, que
// queda en su sitio (el último parámetro).
static size_t pack_rest(KValue* args, size_t argc, size_t first, KValue* rest) {
    *rest = dc_array_new(argc > first ? argc - first : 1);
    for (size_t i = first; i < argc; i++) {
        dc_array_push(*rest, args[i]);
        dc_release(args[i]);
    }
    return argc < first ? argc : first;
}

// Soltar un valor que casi siempre es un número o null: sin llamar a DataCore.
static inline void drop(KValue v) { if (kv_is_handle(v)) dc_release(v); }

// owned: el marco se queda con la referencia de function que tenía quien llama,
// en vez de retenerla aquí y que él la suelte.
static inline __attribute__((always_inline)) bool enter_function(VM* vm, KValue function, KValue* args, size_t argc,
                                                                 size_t return_pc, bool owned) {
    // Un closure ({__call, __env}): la función y los valores capturados.
    KValue callee = function;
    KValue env = KV_NULL;
    if (kv_type(function) != TYPE_USER_FUNCTION) {
        KValue inner;
        if (closure_parts(function, &inner, &env)) {
            function = inner;
        } else {
            env = dc_is_dict(function) ? dc_dict_get(function, "__env") : KV_NULL;
            function = vm_closure_function(function);
        }
    }
    DcUserFunction* fn = kv_type(function) == TYPE_USER_FUNCTION ? arena_get_unchecked(function) : NULL;
    if (!vm || !fn || (__builtin_expect(vm->call_depth >= vm->call_cap, 0) && !vm_frames_reserve(vm, 1))) {
        if (vm && fn) SCRIPT_ERROR("CALL: call stack overflow (depth %zu)", vm->call_depth);
        for (size_t i = 0; i < argc; i++) dc_release(args[i]);
        return false;
    }
    // Una función compilada empieza con OP_ENTER n: sus locales van por
    // posición (parámetros en las primeras).
    DcBuffer* code = vm->bytecode->buffer;
    size_t body = fn->bytecode_offset;
    if (body + 3 > code->head || code->buffer[body] != OP_ENTER) {
        LOG_ERROR("CALL: the function body at %zu does not start with ENTER", body);
        for (size_t i = 0; i < argc; i++) dc_release(args[i]);
        return false;
    }
    uint16_t nlocals = 0;
    memcpy(&nlocals, code->buffer + body + 1, sizeof nlocals);
    if (nlocals < fn->param_count) nlocals = (uint16_t)fn->param_count;
    if (vm->locals_top + nlocals > vm->locals_cap && !locals_grow(vm, nlocals)) {
        for (size_t i = 0; i < argc; i++) dc_release(args[i]);
        return false;
    }
    KValue rest = KV_NULL;
    size_t rest_slot = SIZE_MAX;
    if (__builtin_expect(body + 3 < code->head && (uint8_t)code->buffer[body + 3] == OP_REST && fn->param_count > 0, 0)) {
        rest_slot = (size_t)fn->param_count - 1;
        argc = pack_rest(args, argc, rest_slot, &rest);
    }
    CallFrame* frame = &vm->call_stack[vm->call_depth++];
    frame->return_pc = return_pc;
    frame->frame_start = vm->sp;
    frame->saved_context = vm->context;   // la referencia pasa al frame
    frame->nlocals = nlocals;
    frame->locals_base = vm->locals_top;
    frame->callee = callee;
    if (!owned) dc_retain(callee);
    // Las globales: si la VM no las tenía aparte, son el ámbito de arriba.
    if (kv_is_null(vm->globals) && vm->call_depth == 1) {
        vm->globals = vm->context;
        dc_retain(vm->globals);
    }
    // Sin locales, vm->locals puede ser NULL (y NULL + n es UB aunque no se lea).
    KValue* l = vm->locals ? vm->locals + vm->locals_top : NULL;
    size_t given = argc < (size_t)fn->param_count ? argc : (size_t)fn->param_count;
    for (size_t i = 0; i < given; i++) l[i] = args[i];   // la referencia pasa
    for (size_t i = given; i < nlocals; i++) l[i] = KV_NULL;
    for (size_t i = (size_t)fn->param_count; i < argc; i++) dc_release(args[i]);
    if (rest_slot != SIZE_MAX) l[rest_slot] = rest;
    // Variables capturadas: [slot, valor, slot, valor...] (copias).
    uint32_t env_len = !kv_is_null(env) && dc_is_array(env) ? dc_array_len(env) : 0;
    for (uint32_t k = 0; k + 1 < env_len; k += 2) {
        int64_t slot = kv_to_int64(dc_array_get(env, k));
        if (slot < 0 || slot >= nlocals) continue;
        KValue value = dc_array_get(env, k + 1);
        dc_retain(value);
        dc_release(l[slot]);
        l[slot] = value;
    }
    vm->locals_top += nlocals;
    vm->context = KV_NULL;   // tabla de locales por nombre: solo si hace falta
    vm->pc = body + 3;
    code->tail = vm->pc;
    return true;
}

bool vm_enter_user_function(VM* vm, KValue function, KValue* args, size_t argc, size_t return_pc) {
    return enter_function(vm, function, args, argc, return_pc, false);
}

bool vm_enter_owned(VM* vm, KValue function, KValue* args, size_t argc, size_t return_pc) {
    return enter_function(vm, function, args, argc, return_pc, true);
}

void vm_leave_function(VM* vm, KValue result) {
    if (!vm || vm->call_depth == 0) { dc_release(result); return; }
    CallFrame* frame = &vm->call_stack[--vm->call_depth];
    // Un return dentro de un try lo cierra.
    while (__builtin_expect(vm->try_count > 0, 0) && vm->tries[vm->try_count - 1].depth > vm->call_depth) vm->try_count--;
    // Lo que el cuerpo dejó en el stack (p. ej. al salir con return a mitad
    // de una expresión) no pertenece al que llama.
    while (vm->sp > frame->frame_start) drop(vm_stack_pop(vm));
    for (size_t i = frame->locals_base; i < vm->locals_top; i++) drop(vm->locals[i]);
    vm->locals_top = frame->locals_base;
    drop(vm->context);
    vm->context = frame->saved_context;
    frame->saved_context = KV_NULL;
    dc_release(frame->callee);
    frame->callee = KV_NULL;
    vm->pc = frame->return_pc;
    if (vm->bytecode && vm->bytecode->buffer) vm->bytecode->buffer->tail = vm->pc;
    vm_stack_push(vm, result);
}

void vm_release_functions(VM* vm) {
    if (!vm) return;
    for (uint32_t i = 0; i < vm->function_count; i++) dc_release(vm->functions[i]);
    free(vm->functions);
    vm->functions = NULL;
    vm->function_count = vm->function_cap = 0;
}

// Una llamada parada en un await (vm_call_task). Los marcos guardan
// frame_start y locals_base relativos a lo que la tarea se llevó, para
// volver a ponerlos encima de la pila que haya al seguir.
struct VmTask {
    KValue     waiter;       // lo que espera (con referencia)
    bool       await_call;   // espera automática: pc ya está pasada la llamada
    size_t     pc;
    KValue     context;      // ámbito en el await (con referencia)
    KValue*    stack;
    size_t     nstack;
    CallFrame* frames;
    size_t     nframes;
    KValue*    locals;
    size_t     nlocals;
    VmTry*     tries;        // los try abiertos en sus funciones (depth y sp, relativos)
    size_t     ntries;
};

void vm_task_free(VmTask* t) {
    if (!t) return;
    dc_release(t->waiter);
    dc_release(t->context);
    for (size_t i = 0; i < t->nstack; i++) dc_release(t->stack[i]);
    for (size_t i = 0; i < t->nframes; i++) {
        dc_release(t->frames[i].saved_context);
        dc_release(t->frames[i].callee);
    }
    for (size_t i = 0; i < t->nlocals; i++) dc_release(t->locals[i]);
    free(t->stack);
    free(t->frames);
    free(t->locals);
    free(t->tries);
    free(t);
}

bool vm_task_ready(const VmTask* t) {
    return !t || waiter_is_done(t->waiter);
}

// La función se paró en un await: se lleva su parte de la VM (encima de
// base_depth/base_sp) y deja la VM como si la llamada hubiera vuelto.
static VmTask* task_capture(VM* vm, size_t base_depth, size_t base_sp) {
    VmTask* t = calloc(1, sizeof *t);
    size_t nframes = vm->call_depth - base_depth;
    size_t nstack = vm->sp - base_sp;
    size_t base_locals = vm->call_stack[base_depth].locals_base;
    size_t nlocals = vm->locals_top > base_locals ? vm->locals_top - base_locals : 0;
    if (t) {
        t->frames = malloc(nframes * sizeof *t->frames);
        t->stack = nstack ? malloc(nstack * sizeof *t->stack) : NULL;
        t->locals = nlocals ? malloc(nlocals * sizeof *t->locals) : NULL;
        while (t->ntries < vm->try_count && vm->tries[vm->try_count - 1 - t->ntries].depth > base_depth) t->ntries++;
        t->tries = t->ntries ? malloc(t->ntries * sizeof *t->tries) : NULL;
        if (!t->frames || (nstack && !t->stack) || (nlocals && !t->locals) || (t->ntries && !t->tries)) {
            free(t->frames); free(t->stack); free(t->locals); free(t->tries); free(t);
            t = NULL;
        }
    }
    if (!t) {
        // Sin memoria: la función se abandona como si hubiera fallado.
        LOG_ERROR("vm_call_task: out of memory; the function is dropped");
        vm->await_call = false;
        while (vm->call_depth > base_depth) vm_leave_function(vm, KV_NULL);
        while (vm->sp > base_sp) dc_release(vm_stack_pop(vm));
        return NULL;
    }
    t->await_call = vm->await_call;
    vm->await_call = false;
    vm->try_count -= t->ntries;
    for (size_t i = 0; i < t->ntries; i++) {
        t->tries[i] = vm->tries[vm->try_count + i];
        t->tries[i].depth -= base_depth;
        t->tries[i].sp -= base_sp;
    }
    t->pc = vm->pc;
    t->waiter = vm->stack[vm->sp - 1];       // AWAIT y las automáticas la dejan arriba
    dc_retain(t->waiter);
    // Valores de la pila, marcos y locales: las referencias pasan a la tarea.
    memcpy(t->stack, vm->stack + base_sp, nstack * sizeof *t->stack);
    t->nstack = nstack;
    vm->sp = base_sp;
    memcpy(t->frames, vm->call_stack + base_depth, nframes * sizeof *t->frames);
    t->nframes = nframes;
    for (size_t i = 0; i < nframes; i++) {
        t->frames[i].frame_start -= base_sp;
        t->frames[i].locals_base -= base_locals;
        vm->call_stack[base_depth + i].saved_context = KV_NULL;
        vm->call_stack[base_depth + i].callee = KV_NULL;
    }
    if (nlocals) memcpy(t->locals, vm->locals + base_locals, nlocals * sizeof *t->locals);
    t->nlocals = nlocals;
    vm->locals_top = base_locals;
    vm->call_depth = base_depth;
    // El ámbito vuelve al de quien llamó (el que guardó el primer marco).
    t->context = vm->context;
    vm->context = t->frames[0].saved_context;
    t->frames[0].saved_context = KV_NULL;
    return t;
}

bool vm_must_stop(const VM* vm) {
    if (atomic_load_explicit(&vm->stop_requested, memory_order_relaxed)) return true;
    if (!vm->deadline_ms) return false;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 > vm->deadline_ms;
}

// Fuera de línea: dentro, las llamadas de un map van un 6 % más lentas.
static __attribute__((noinline, cold)) void collect_check(void) { dc_collect_check(); }

// Instrucciones entre dos miradas a vm_must_stop (menos de 1 ms).
#define NESTED_BUDGET 16384

// Ejecuta hasta que la función que empieza en base_depth vuelva (o se pare,
// si task no es NULL). Restaura pc, tail y running del que llama. stopped: ya
// se paró (un error, exit()) en el código compilado; solo falta recogerlo.
static KValue run_nested(VM* vm, size_t base_depth, size_t base_sp, size_t saved_pc,
                         size_t saved_tail, bool saved_running, VmTask** task, bool stopped) {
    KValue result = KV_NULL;
    size_t saved_task_base = vm->task_base;
    vm->task_base = task ? base_depth : VM_NO_DEPTH;
    vm->running = true;
    while (!stopped && vm->running && vm->call_depth > base_depth) {
        if (!vm_execute_run(vm, NESTED_BUDGET, SIZE_MAX, base_depth)) break;
        if (__builtin_expect(vm->call_depth > base_depth, 0)) collect_check();   // una función larga (en el demonio está apagado)
        if (vm->task_yield) break;
        if (vm->call_depth > base_depth && vm_must_stop(vm)) break;
    }
    if (vm->task_yield) {
        vm->task_yield = false;
        *task = task_capture(vm, base_depth, base_sp);
    } else {
        if (vm->call_depth > base_depth) {
            // Con exit() o parada desde fuera la función no termina: no es un error suyo.
            // Ni un error que va al catch de más afuera, ni un throw que ya se dijo.
            if (!vm->exit_requested && !vm->has_error && !vm->uncaught && !vm_must_stop(vm)) SCRIPT_ERROR("vm_call: the function ended with an error");
            while (vm->call_depth > base_depth) vm_leave_function(vm, KV_NULL);
        }
        if (vm->sp > base_sp) result = vm_stack_pop(vm);
        while (vm->sp > base_sp) dc_release(vm_stack_pop(vm));
    }
    vm->task_base = saved_task_base;
    vm->pc = saved_pc;
    vm->bytecode->buffer->tail = saved_tail;
    // Tras exit() la VM sigue parada: el que llamó (un evento, un map) tampoco
    // sigue. Igual con un error que espera a un catch de más afuera.
    vm->running = saved_running && !vm->exit_requested && !vm->has_error && !vm->uncaught;
    return result;
}

// Una función que llama un plugin (un onClick, una tarea) no ve los try de
// fuera: sus errores se dicen y el plugin sigue. La que llama la VM (un map) sí.
typedef struct { size_t try_base; bool in_plugin, isolated; } NestedCall;

static bool nested_begin(VM* vm, NestedCall* n, bool isolated) {
    if (vm->nested >= VM_NESTED_MAX) {
        SCRIPT_ERROR("CALL: too many functions called from inside map, forEach... (depth %zu)", vm->nested);
        return false;
    }
    vm->nested++;
    *n = (NestedCall){ vm->try_base, vm->in_plugin, isolated || vm->in_plugin };
    if (n->isolated) vm->try_base = vm->try_count;
    vm->in_plugin = false;
    return true;
}

static void nested_end(VM* vm, const NestedCall* n, bool saved_running) {
    vm->nested--;
    vm->try_base = n->try_base;
    vm->in_plugin = n->in_plugin;
    // El bucle de un plugin (una ventana, un servidor) solo hace llamadas cortas:
    // se mira al acabar cada una. Las de un map, no: cuesta, y ya lo hará quien lo llamó.
    if (__builtin_expect(n->isolated, 0)) collect_check();
    if (n->isolated && vm->uncaught) {
        vm->uncaught = false;
        vm->running = saved_running && !vm->exit_requested;
    }
}

bool vm_is_native(KValue function) {
    return kv_type(function) == TYPE_FUNCTION ||
           (dc_is_dict(function) && kv_type(dc_dict_get(function, "__call")) == TYPE_FUNCTION);
}

KValue vm_call_native(VM* vm, KValue function, KValue args) {
    KContext kctx = { .vm = vm, .globals = vm_globals_of(vm) };
    KValue self = kctx.globals;
    if (kv_type(function) != TYPE_FUNCTION) {
        // Objeto llamable (como las funciones de ffi): self es el objeto.
        self = function;
        function = dc_dict_get(function, "__call");
    }
    DcFunction* fn = arena_get_unchecked(function);
    if (!fn || fn->abi != DC_FUN_ABI_KVALUE) return KV_NULL;
    dc_retain(function);   // el objeto puede cambiar su __call mientras tanto
    bool in_plugin = vm->in_plugin;
    vm->in_plugin = true;
    KValue result = ((DcFun)fn->fn)(&kctx, args, self);
    vm->in_plugin = in_plugin;
    dc_release(function);
    return result;
}

static KValue call_impl(VM* vm, KValue function, const KValue* args, size_t argc, VmTask** task) {
    if (task) *task = NULL;
    // Tras exit(), o con un error camino de su catch, no se ejecuta nada más.
    if (!vm || vm->exit_requested || vm->has_error || vm->uncaught) return KV_NULL;
    if (__builtin_expect(atomic_load_explicit(&vm->stop_requested, memory_order_relaxed) || vm->deadline_ms, 0) &&
        vm_must_stop(vm)) return KV_NULL;   // el map que se cortó no sigue con los demás
    if (vm_is_native(function)) {
        KValue array = dc_array_new(argc);
        for (size_t i = 0; i < argc; i++) dc_array_push(array, args[i]);
        KValue result = vm_call_native(vm, function, array);
        dc_release(array);
        if (kv_type(result) == TYPE_WAITER && waiter_is_auto(result)) {
            // Espera automática desde código nativo (un map, un onClick):
            // quien llama recibe el resultado; se espera en este hilo.
            waiter_wait(result, -1);
            KValue r = waiter_result(result);
            dc_release(result);
            result = r;
        }
        return result;
    }
    if ((kv_type(function) != TYPE_USER_FUNCTION && kv_is_null(vm_closure_function(function))) ||
        !vm->bytecode || !vm->bytecode->buffer) {
        SCRIPT_ERROR("vm_call: the value is not a function (%s)", dc_kind_name(function));
        return KV_NULL;
    }

    // Se guarda dónde estaba la VM (puede estar en medio de una instrucción
    // nativa que llamó aquí) y se ejecuta solo hasta que la función vuelva.
    size_t saved_pc = vm->pc;
    size_t saved_tail = vm->bytecode->buffer->tail;
    bool saved_running = vm->running;
    size_t base_depth = vm->call_depth;
    size_t base_sp = vm->sp;

    NestedCall nested;
    if (!nested_begin(vm, &nested, task != NULL)) return KV_NULL;
    KValue owned[argc ? argc : 1];
    for (size_t i = 0; i < argc; i++) { owned[i] = args[i]; dc_retain(owned[i]); }
    if (!vm_enter_user_function(vm, function, owned, argc, saved_pc)) {
        vm->pc = saved_pc;
        vm->bytecode->buffer->tail = saved_tail;
        vm->running = saved_running && !vm->has_error;
        nested_end(vm, &nested, saved_running);
        return KV_NULL;
    }
    bool stopped = false;
#if VM_HAS_JIT
    // Un map o un sort con una función compilada: directamente a su código.
    JitCode code = task || vm->debug ? NULL : vm_jit_function(vm, vm->pc - BC_ENTER_SIZE);
    if (code) {
        size_t saved_task_base = vm->task_base;
        VM* before = kvm_current_swap(vm);   // para el sitio de los errores, como vm_execute_run
        vm->task_base = VM_NO_DEPTH;
        vm->running = true;
        JitCtx ctx = { .budget = NESTED_BUDGET, .end = SIZE_MAX, .base_depth = base_depth };
        vm_jit_run(vm, &ctx, code);
        kvm_current_swap(before);
        vm->task_base = saved_task_base;
        // Un error con su catch dentro de esta función sigue en él, con run_nested.
        if (!(vm->has_error && vm_error_catch(vm, base_depth)))
            stopped = !vm->running || vm->has_error || vm->uncaught || vm->exit_requested;
        if (!stopped && vm->call_depth == base_depth) {
            KValue value = vm->sp > base_sp ? vm_stack_pop(vm) : KV_NULL;
            vm->pc = saved_pc;
            vm->bytecode->buffer->tail = saved_tail;
            vm->running = saved_running;
            nested_end(vm, &nested, saved_running);
            return value;
        }
    }
#endif
    KValue result = run_nested(vm, base_depth, base_sp, saved_pc, saved_tail, saved_running, task, stopped);
    nested_end(vm, &nested, saved_running);
    return result;
}

KValue vm_call(VM* vm, KValue function, const KValue* args, size_t argc) {
    return call_impl(vm, function, args, argc, NULL);
}

KValue vm_call_task(VM* vm, KValue function, const KValue* args, size_t argc, VmTask** task) {
    return call_impl(vm, function, args, argc, task);   // sin task, como vm_call
}

KValue vm_task_resume(VM* vm, VmTask* t, VmTask** next) {
    if (next) *next = NULL;
    if (!t) return KV_NULL;
    if (!vm || vm->exit_requested || !vm->bytecode || !vm->bytecode->buffer ||
        !vm_frames_reserve(vm, t->nframes)) {
        if (vm && !vm->exit_requested) LOG_ERROR("vm_task_resume: cannot resume the function");
        vm_task_free(t);
        return KV_NULL;
    }
    if (vm->locals_top + t->nlocals > vm->locals_cap && !locals_grow(vm, t->nlocals)) {
        LOG_ERROR("vm_task_resume: out of memory");
        vm_task_free(t);
        return KV_NULL;
    }
    NestedCall nested;
    if (!nested_begin(vm, &nested, true)) {
        vm_task_free(t);
        return KV_NULL;
    }
    size_t saved_pc = vm->pc;
    size_t saved_tail = vm->bytecode->buffer->tail;
    bool saved_running = vm->running;
    size_t base_depth = vm->call_depth;
    size_t base_sp = vm->sp;
    size_t base_locals = vm->locals_top;

    // Todo vuelve encima de lo que hay ahora; las referencias pasan a la VM.
    for (size_t i = 0; i < t->nstack; i++) vm_stack_push(vm, t->stack[i]);
    for (size_t i = 0; i < t->nframes; i++) {
        CallFrame f = t->frames[i];
        f.frame_start += base_sp;
        f.locals_base += base_locals;
        vm->call_stack[vm->call_depth++] = f;
    }
    if (t->nlocals) memcpy(vm->locals + base_locals, t->locals, t->nlocals * sizeof *t->locals);
    vm->locals_top = base_locals + t->nlocals;
    for (size_t i = 0; i < t->ntries; i++) {
        if (!vm_try_push(vm, t->tries[i].catch_pc)) break;
        vm->tries[vm->try_count - 1].depth = base_depth + t->tries[i].depth;
        vm->tries[vm->try_count - 1].sp = base_sp + t->tries[i].sp;
    }
    // El primer marco vuelve al que la sigue ahora (su pc y su ámbito).
    vm->call_stack[base_depth].return_pc = saved_pc;
    vm->call_stack[base_depth].saved_context = vm->context;
    vm->context = t->context;
    vm->pc = t->pc;
    vm->bytecode->buffer->tail = t->pc;
    vm->await_call = t->await_call;
    dc_release(t->waiter);
    free(t->stack);
    free(t->frames);
    free(t->locals);
    free(t->tries);
    free(t);

    KValue result = run_nested(vm, base_depth, base_sp, saved_pc, saved_tail, saved_running, next, false);
    nested_end(vm, &nested, saved_running);
    return result;
}

// ============================================================================
// FUNCIONES DE UTILIDAD
// ============================================================================

void vm_clear_wait_state(VM* vm) {
    if (!vm) return;
    // Se llama desde el hilo de waiters: decremento atómico sin bajar de 0.
    // wait_reason no se toca aquí porque es de la VM.
    int cur = atomic_load(&vm->pending_waiters);
    while (cur > 0 && !atomic_compare_exchange_weak(&vm->pending_waiters, &cur, cur - 1)) {
    }
}

bool vm_is_waiting(const VM* vm) {
    if (!vm) return false;
    // Suspendida en `await`: hasta que termine ese waiter. Terminada: hasta
    // que terminen todos los suyos.
    if (atomic_load(&((VM*)vm)->awaiting)) return true;
    return atomic_load(&((VM*)vm)->end_waiting) && atomic_load(&((VM*)vm)->pending_waiters) > 0;
}
