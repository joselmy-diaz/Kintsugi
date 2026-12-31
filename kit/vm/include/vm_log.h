#ifndef KINTSUGI_VM_LOG_H
#define KINTSUGI_VM_LOG_H

// Errores y avisos con el sitio del programa: mientras una VM ejecuta en
// este hilo, LOG_ERROR y LOG_WARN llevan delante "app.pz:12:" (o
// "app.pz:12 (in f):"), también los de los plugins ("app.pz:3: daemon.read:
// ..."). Fuera de la ejecución (el demonio, la carga) salen como antes.
// logging.h es de DataCore (submódulo): aquí solo se redefinen sus macros.

#include <stddef.h>
#include "logging.h"

/** "app.pz:12:" de lo que ejecuta este hilo, o "" (sin VM o sin información de depuración). */
const char* kvm_where_now(char* out, size_t size);

/** Como vm_log_internal, con el sitio del programa delante si hay uno. */
void kvm_log(LogLevel level, const char* file, int line, const char* format, ...)
    __attribute__((format(printf, 4, 5)));

/** El script que ejecuta este hilo tuvo un error (VM.failed). Sin VM, nada. */
void kvm_script_failed(void);

// Un error del programa (no del sistema): lo dice y deja la VM marcada.
#define SCRIPT_ERROR(...) do { kvm_script_failed(); LOG_ERROR(__VA_ARGS__); } while (0)

#undef LOG_ERROR
#undef LOG_WARN
#define LOG_ERROR(...) kvm_log(LOG_LEVEL_ERROR, __FILE__, __LINE__, __VA_ARGS__)
#define LOG_WARN(...)  kvm_log(LOG_LEVEL_WARN, __FILE__, __LINE__, __VA_ARGS__)

#endif
