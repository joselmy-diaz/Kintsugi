// Perfil por opcode (fase 0 del JIT, docs/implementation/jit.md).
//
// Solo con -DKINTSUGI_PROFILE (preset `profile`). Dos medidas:
//   - recuento exacto de cada opcode (un contador por hilo, sin atómicos);
//   - tiempo por muestreo: un temporizador SIGPROF mira cada 100 µs qué
//     opcode se está ejecutando, o si la VM está entre dos (despacho:
//     dispatch_done y la lectura del opcode siguiente).
// En cada instrucción solo se escribe una variable del hilo y se suma un
// contador, así que el programa apenas se frena y los porcentajes valen.
// Al salir el proceso escribe una tabla en stderr, o en KINTSUGI_PROFILE_OUT.
// Sin KINTSUGI_PROFILE las macros no generan nada.
#ifndef KINTSUGI_VM_PROFILE_H
#define KINTSUGI_VM_PROFILE_H

#include <stdint.h>

#ifdef KINTSUGI_PROFILE
// Qué está haciendo el hilo: 0..255 un opcode, VM_PROF_DISPATCH entre dos,
// VM_PROF_OUTSIDE fuera del executor (compilar, cargar, plugins...).
enum { VM_PROF_DISPATCH = 256, VM_PROF_OUTSIDE = 257, VM_PROF_SLOTS = 258 };
// initial-exec: acceso directo (sin __tls_get_addr en cada instrucción).
extern __thread volatile int vm_prof_where __attribute__((tls_model("initial-exec")));
extern __thread uint64_t* vm_prof_counts __attribute__((tls_model("initial-exec")));
/** Primera instrucción del hilo: reserva sus contadores y arranca el temporizador. */
void vm_profile_thread_init(void);

#define PROF_VARS int prof_saved = (vm_prof_counts ? 0 : (vm_profile_thread_init(), 0)), \
                      prof_outer = vm_prof_where; (void)prof_saved
#define PROF_START() (vm_prof_counts[opcode]++, vm_prof_where = opcode)
#define PROF_END(op) (vm_prof_where = VM_PROF_DISPATCH)
// Al salir de vm_execute_run: vuelve a lo que hacía quien llamó (vm_call anida).
#define PROF_LEAVE() (vm_prof_where = prof_outer)
#else
#define PROF_VARS
#define PROF_START() ((void)0)
#define PROF_END(op) ((void)0)
#define PROF_LEAVE() ((void)0)
#endif

#endif
