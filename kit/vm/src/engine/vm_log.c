/**
 * @file vm_log.c
 * @brief Mensajes de la VM con el sitio del programa ("app.pz:12 (in f):").
 *
 * LOG_ERROR y LOG_WARN (vm_log.h) llegan a kvm_log, que mira qué VM ejecuta
 * este hilo: dentro de un try, un error va a su catch (errors.c).
 */
#include "VMInstruction.h"
#include "bytecode.h"
#include "logging.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

const char* vm_where(VM* vm, size_t pc, char* out, size_t size) {
    uint32_t line = 0;
    const char* file = NULL;
    const BcDebug* d = vm && vm->bytecode ? vm->bytecode->debug : NULL;
    if (!bcDebugWhere(d, pc, &line, &file)) {
        snprintf(out, size, "[%04zu]", pc);
        return out;
    }
    const char* base = file ? strrchr(file, '/') : NULL;
    base = base ? base + 1 : (file && *file ? file : "line");
    const BcDebugFunction* fn = bcDebugFunctionAt(d, pc);
    if (fn && fn->name) snprintf(out, size, "%s:%u (in %s):", base, line, fn->name);
    else snprintf(out, size, "%s:%u:", base, line);
    return out;
}

static _Thread_local VM* g_vm_actual;

VM* kvm_current_swap(VM* vm) {
    VM* antes = g_vm_actual;
    g_vm_actual = vm;
    return antes;
}

void kvm_script_failed(void) {
    // Dentro de un try no es un fallo del programa: LOG_ERROR lo lleva al catch.
    if (g_vm_actual && !vm_error_caught(g_vm_actual)) g_vm_actual->failed = true;
}

const char* kvm_where_now(char* out, size_t size) {
    VM* vm = g_vm_actual;
    out[0] = '\0';
    // Sin información de depuración, "[0042]" no ayuda en un mensaje de un plugin.
    if (!vm || !vm->bytecode || !vm->bytecode->debug || vm->pc == 0) return out;
    uint32_t line = 0;
    const char* file = NULL;
    if (!bcDebugWhere(vm->bytecode->debug, vm->pc - 1, &line, &file)) return out;
    return vm_where(vm, vm->pc - 1, out, size);
}

void kvm_log(LogLevel level, const char* file, int line, const char* format, ...) {
    // Un error de una función nativa dentro de un try va al catch.
    VM* vm = level == LOG_LEVEL_ERROR ? g_vm_actual : NULL;
    bool caught = vm && vm_error_caught(vm);
    if (!caught && log_get_level() > level) return;
    char mensaje[4096];
    va_list ap;
    va_start(ap, format);
    vsnprintf(mensaje, sizeof mensaje, format, ap);
    va_end(ap);
    if (caught) {
        vm_error_raise(vm, vm->pc ? vm->pc - 1 : 0, mensaje);
        return;
    }
    char sitio[320], camino[2048] = "";
    kvm_where_now(sitio, sizeof sitio);
    if (vm && sitio[0]) vm_error_trace(vm, camino, sizeof camino);
    vm_log_internal(level, file, line, "%s%s%s%s", sitio, sitio[0] ? " " : "", mensaje, camino);
}
