// JIT de base (docs/implementation/jit.md, fase 2): los bucles y las
// funciones calientes del bytecode pasan a código máquina con sljit.
//
// El código compilado trabaja sobre el mismo estado que el intérprete
// (vm->stack, vm->sp, vm->locals, los marcos) y al salir deja vm->pc en una
// instrucción. Las instrucciones sencillas (locales, constantes, saltos,
// aritmética y comparaciones de enteros, globales con su celda) van en
// línea; todas las demás las ejecuta el intérprete, una sola, con
// vm_jit_step. Así la semántica sigue en un solo sitio (executor.c).
//
// Solo con KINTSUGI_JIT (CMake) y el modelo de valores KV64.
#ifndef KINTSUGI_JIT_H
#define KINTSUGI_JIT_H

#include <stddef.h>
#include <stdbool.h>
#include "VMInstruction.h"
#include "bytecode.h"

#if defined(KINTSUGI_JIT) && defined(KV_QNAN)
#define VM_HAS_JIT 1
#else
#define VM_HAS_JIT 0
#endif

typedef enum { JIT_MODE_OFF = 0, JIT_MODE_ON = 1, JIT_MODE_ALWAYS = 2 } JitMode;

/** Modo del proceso: KINTSUGI_JIT=off|on|always (por defecto on), o el que
 *  ponga vm_jit_set_mode (el demonio lo apaga). OFF si no hay JIT. */
JitMode vm_jit_mode(void);
void vm_jit_set_mode(JitMode mode);
/** Bucles y funciones compilados de un bytecode (vm.state().jit_loops). */
size_t vm_jit_loops(const BcStruct* bc);

#if VM_HAS_JIT

// Lo que el código compilado necesita del execute_run que lo llamó.
typedef struct JitCtx JitCtx;

// entry: el pc donde empieza (la cabecera del bucle, el cuerpo de la función o
// la instrucción tras una llamada, vm_jit_resume).
typedef long (*JitCode)(VM* vm, JitCtx* ctx, size_t entry);

struct JitCtx {
    size_t budget;       // instrucciones que quedan (cada salto atrás cuenta una)
    size_t end;          // límite de pc de execute_run
    size_t base_depth;   // profundidad base de execute_run
    JitCode next;        // la función compilada a la que se acaba de entrar, o NULL
};

// Cómo vuelve el código compilado (y vm_jit_step).
enum {
    JIT_CONTINUE = 0,   // (solo vm_jit_step) sigue con la instrucción siguiente
    JIT_EXIT = 1,       // el intérprete sigue en vm->pc
    JIT_RETURN = 2,     // execute_run debe volver ya (error, fin, espera, presupuesto)
};

/** El bucle [start, end) ya compilado, o lo compila. NULL si no se puede
 *  (instrucción desconocida, sin memoria ejecutable) o aún no toca. jmp_pc:
 *  el salto hacia atrás que lo cierra (su casilla BcFast lleva la cuenta). */
JitCode vm_jit_loop(VM* vm, size_t jmp_pc, size_t start, size_t end);
/** El código que sigue en pc (la vuelta de una llamada dentro de un bucle
 *  compilado), o NULL. */
JitCode vm_jit_resume(VM* vm, size_t pc);
/** La función cuyo OP_ENTER está en body ya compilada, o la compila. NULL si no
 *  se puede o aún no toca. */
JitCode vm_jit_function(VM* vm, size_t body);
/** Ejecuta code desde vm->pc y los códigos que le siguen (la función a la que
 *  llama, la vuelta de una llamada) mientras los haya. Devuelve JIT_RETURN o
 *  JIT_EXIT, como cada uno de ellos. */
long vm_jit_run(VM* vm, JitCtx* ctx, JitCode code);
/** Libera el código compilado de un bytecode (freeBcStruct). */
void vm_jit_free(BcStruct* bc);

// Lo que llama el código compilado (vm_jit_step, en executor.c; el resto, en runtime.c).
long vm_jit_step(VM* vm, JitCtx* ctx, size_t op_pc, size_t next_pc);
long vm_jit_call(VM* vm, JitCtx* ctx, long argc, long next_pc);
long vm_jit_return(VM* vm);
void vm_jit_load_fn(VM* vm, long idx);
long vm_jit_load_var(VM* vm, BcFast* fs);
long vm_jit_store_var(VM* vm, BcFast* fs);
long vm_jit_pop_truthy(VM* vm);
long vm_jit_numbers(VM* vm, long op);
long vm_jit_keep(VM* vm, long on_true);
/** Lee el operando cuyo byte de tipo está en `at` (con su referencia) y
 *  dice dónde termina. false si no se puede leer. */
bool vm_jit_operand(VM* vm, size_t at, KValue* out, size_t* next);

#endif
#endif
