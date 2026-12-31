/**
 * @file errors.c
 * @brief Errores del programa: el mensaje con su sitio y por dónde se llegó, y
 *        try / catch / throw (OP_TRY, OP_END_TRY, OP_THROW).
 *
 * Sin un try alrededor, un error se escribe y el programa sigue (con null),
 * como siempre. Dentro de un try, vm_error deja el error en vm->error y para el
 * bucle de instrucciones (running = false): así el executor no comprueba nada
 * de más en cada instrucción. vm_execute_run ve que hay uno pendiente y
 * vm_error_catch lleva la VM a su catch.
 *
 * Un try no ve los errores de las funciones a las que llama un plugin (el
 * onClick de una ventana abierta dentro del try): try_base marca hasta dónde
 * se mira. Los de un map o un forEach sí (los llama la propia VM).
 */
#include "VMInstruction.h"
#include "bytecode.h"
#include "kintsugi_calls.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRACE_LINES 8

bool vm_try_push(VM* vm, size_t catch_pc) {
    if (vm->try_count == vm->try_cap) {
        size_t cap = vm->try_cap ? vm->try_cap * 2 : 8;
        VmTry* grown = realloc(vm->tries, cap * sizeof *grown);
        if (!grown) return false;
        vm->tries = grown;
        vm->try_cap = cap;
    }
    vm->tries[vm->try_count++] = (VmTry){ .depth = vm->call_depth, .sp = vm->sp, .catch_pc = catch_pc };
    return true;
}

bool vm_error_caught(const VM* vm) {
    return vm->has_error || vm->try_count > vm->try_base;
}

// "app.pz:12 (in f)", sin los dos puntos de vm_where.
static void place(VM* vm, size_t pc, char* out, size_t size) {
    vm_where(vm, pc, out, size);
    size_t n = strlen(out);
    if (n && out[n - 1] == ':') out[n - 1] = '\0';
}

// Desde dónde se llamó a la función del marco i.
static void caller_place(VM* vm, size_t i, char* out, size_t size) {
    size_t back = vm->call_stack[i].return_pc;
    place(vm, back ? back - 1 : 0, out, size);
}

static bool has_places(const VM* vm) {
    return vm->bytecode && vm->bytecode->debug;
}

static void put(KValue object, const char* key, KValue value) {
    dc_dict_put(object, key, value);
    dc_release(value);
}

// {message, file, line, function, trace}: lo que recibe catch (e).
static KValue error_object(VM* vm, size_t pc, const char* message) {
    KValue e = dc_tree_new();
    put(e, "message", dc_string_new(message));
    if (!has_places(vm)) return e;
    uint32_t line = 0;
    const char* file = NULL;
    if (bcDebugWhere(vm->bytecode->debug, pc, &line, &file)) {
        const char* base = file ? strrchr(file, '/') : NULL;
        put(e, "file", dc_string_new(base ? base + 1 : file ? file : ""));
        put(e, "line", kv_int(line));
    }
    const BcDebugFunction* fn = bcDebugFunctionAt(vm->bytecode->debug, pc);
    if (fn && fn->name) put(e, "function", dc_string_new(fn->name));
    KValue trace = dc_array_new(4);
    char at[320];
    place(vm, pc, at, sizeof at);
    KValue text = dc_string_new(at);
    dc_array_push(trace, text);
    dc_release(text);
    for (size_t i = vm->call_depth, n = 0; i > 0 && n < TRACE_LINES; i--, n++) {
        caller_place(vm, i - 1, at, sizeof at);
        text = dc_string_new(at);
        dc_array_push(trace, text);
        dc_release(text);
    }
    put(e, "trace", trace);
    return e;
}

const char* vm_error_trace(VM* vm, char* out, size_t size) {
    out[0] = '\0';
    if (!has_places(vm)) return out;
    size_t len = 0, shown = 0;
    char before[320] = "";   // un map y su función en la misma línea: una vez
    for (size_t i = vm->call_depth; i > 0 && len < size; i--) {
        char at[320];
        caller_place(vm, i - 1, at, sizeof at);
        if (strcmp(at, before) == 0) continue;
        memcpy(before, at, sizeof before);
        if (shown++ == TRACE_LINES) {
            snprintf(out + len, size - len, "\n      ... and %zu more", i);
            break;
        }
        int w = snprintf(out + len, size - len, "\n      called from %s", at);
        if (w < 0) break;
        len += (size_t)w;
    }
    return out;
}

// El error (se queda con la referencia) espera a su catch.
static void raise_value(VM* vm, KValue error) {
    if (vm->has_error) { dc_release(error); return; }   // el primero es la causa
    vm->error = error;
    vm->has_error = true;
    vm->running = false;
}

bool vm_error_raise(VM* vm, size_t pc, const char* message) {
    if (!vm_error_caught(vm)) return false;
    if (!vm->has_error) raise_value(vm, error_object(vm, pc, message));
    return true;
}

static void report(VM* vm, size_t pc, const char* message) {
    char where[320], trace[2048];
    vm->failed = true;
    vm_log_internal(LOG_LEVEL_ERROR, __FILE__, __LINE__, "%s %s%s",
                    vm_where(vm, pc, where, sizeof where), message, vm_error_trace(vm, trace, sizeof trace));
    if (vm->debug) vm->debug->error(vm, vm->debug, pc, message);
}

void vm_error(VM* vm, size_t pc, const char* format, ...) {
    char message[4096];
    va_list ap;
    va_start(ap, format);
    vsnprintf(message, sizeof message, format, ap);
    va_end(ap);
    if (!vm_error_raise(vm, pc, message)) report(vm, pc, message);
}

// throw v: un objeto llega igual al catch; otro valor, en {message, value}.
void vm_throw(VM* vm, size_t pc, KValue value) {
    char number[64];
    const char* message = number;
    KValue field = dc_is_dict(value) ? dc_dict_get(value, "message") : KV_NULL;
    if (dc_is_string(value)) message = dc_string_chars(value);
    else if (dc_is_string(field)) message = dc_string_chars(field);
    else vm_concat_text(value, number, sizeof number);
    if (vm_error_caught(vm)) {
        KValue error = value;
        if (dc_is_dict(value)) {
            dc_retain(error);
        } else {
            error = error_object(vm, pc, message);
            dc_dict_put(error, "value", value);
        }
        raise_value(vm, error);
        return;
    }
    // Sin catch: se dice y acaba lo que se estaba ejecutando.
    char text[4096];
    snprintf(text, sizeof text, "uncaught error: %s", message);
    report(vm, pc, text);
    vm->uncaught = true;
    vm->running = false;
}

bool vm_error_catch(VM* vm, size_t base_depth) {
    if (!vm->has_error || vm->try_count <= vm->try_base) return false;
    VmTry t = vm->tries[vm->try_count - 1];
    // Es de una función de más afuera: antes tiene que volver el map (o lo que sea).
    if (base_depth != VM_NO_DEPTH && t.depth <= base_depth) return false;
    while (vm->call_depth > t.depth) vm_leave_function(vm, KV_NULL);
    vm->try_count--;
    // La pila queda como en el try (lo que supone el verificador).
    while (vm->sp > t.sp) dc_release(vm_stack_pop(vm));
    while (vm->sp < t.sp) vm_stack_push(vm, KV_NULL);
    KValue error = vm->error;
    vm->error = KV_NULL;
    vm->has_error = false;
    vm->await_call = false;
    vm->running = true;
    vm_stack_push(vm, error);
    vm->pc = t.catch_pc;
    vm->bytecode->buffer->tail = vm->pc;
    return true;
}

void vm_error_fatal(VM* vm) {
    if (!vm->has_error) return;
    KValue message = dc_dict_get(vm->error, "message");
    char text[4096];
    snprintf(text, sizeof text, "%s", dc_is_string(message) ? dc_string_chars(message) : "error");
    vm_error_reset(vm);
    report(vm, vm->pc ? vm->pc - 1 : 0, text);
}

void vm_error_reset(VM* vm) {
    dc_release(vm->error);
    vm->error = KV_NULL;
    vm->has_error = vm->uncaught = false;
    vm->try_count = vm->try_base = 0;
}
