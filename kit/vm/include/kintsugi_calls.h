/**
 * @file kintsugi_calls.h
 * @brief Lo que un plugin puede pedir a la VM: llamar a funciones del
 *        programa, leer y escribir sus variables y saber dónde está.
 *
 * Parte del SDK (kintsugi_sdk.h): los plugins de otros proyectos se compilan contra esto, sin ver la estructura VM. Lo que hay aquí
 * no cambia de forma; lo nuevo se añade. Si algo tuviera que cambiar, sube
 * KINTSUGI_PLUGIN_API_VERSION y la VM rechaza los plugins de antes.
 */
#ifndef KINTSUGI_CALLS_H
#define KINTSUGI_CALLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "DataCore.h"

typedef struct VM VM;

// ============================================================================
// Llamar a funciones
// ============================================================================

/**
 * Llama a `function` (nativa o del programa) desde C, por ejemplo desde un
 * plugin que recibe un evento. Es reentrante: se puede usar dentro de una
 * función nativa que la VM está ejecutando. `args` son prestados.
 * Devuelve el valor de retorno (referencia nueva) o KV_NULL.
 */
KValue vm_call(VM* vm, KValue function, const KValue* args, size_t argc);

/**
 * Tareas: como vm_call, pero si la función del programa llega a un `await`
 * de una espera pendiente (o a una espera automática como daemon.wait), no
 * bloquea el hilo. Saca de la VM lo que la función tenía (valores de la pila,
 * marcos y locales), deja la VM como antes de la llamada, devuelve KV_NULL y
 * pone *task. Quien llama (el bucle de una ventana) la sigue con
 * vm_task_resume cuando vm_task_ready; lo que se haga entretanto con la VM
 * (dibujar, otros eventos) va encima de la pila como cualquier llamada.
 * Un await dentro de otra llamada nativa (un map) sigue esperando en el sitio.
 */
typedef struct VmTask VmTask;
KValue vm_call_task(VM* vm, KValue function, const KValue* args, size_t argc, VmTask** task);
/** true cuando la espera de la tarea ya terminó (o se canceló). */
bool   vm_task_ready(const VmTask* task);
/** Sigue la tarea (la libera): como vm_call_task, puede volver a pararse (*next). */
KValue vm_task_resume(VM* vm, VmTask* task, VmTask** next);
/** Libera una tarea sin seguirla (al cerrar la ventana). */
void   vm_task_free(VmTask* task);

/**
 * ¿Se puede llamar? Funciones del programa, nativas, closures
 * ({__call: función, __env: [...]}) y objetos con __call nativo.
 */
bool   vm_is_callable(KValue value);

/**
 * ¿Es un closure de los que hace OP_CLOSURE ({__call: función, __env: [...]})?
 * Un objeto del programa con una función en __call se puede llamar, pero son
 * datos suyos: se ve y se guarda entero.
 */
bool   vm_is_closure(KValue value);

// ============================================================================
// Valores
// ============================================================================

/** Igualdad de valores: números por valor, strings por contenido. */
bool   vm_values_equal(KValue a, KValue b);

/**
 * ¿Es `key` un campo interno (__call, __env) de un closure? Un script no los
 * ve ni los cambia: en __env están los valores capturados, y con ellos quien
 * recibe una función (un plugin de un programa, p. ej.) llegaría a los datos
 * de quien la hizo. Leerlos da null, escribirlos es un error y al recorrer la
 * función no salen.
 */
bool vm_hidden_field(KValue object, const char* key);
/**
 * El campo de un objeto como lo ve un script (prestado): KV_NULL si no es un
 * objeto, si no lo tiene o si es interno. Para los plugins que leen un campo
 * con un nombre que elige el programa.
 */
KValue vm_field_get(KValue object, const char* key);

// ============================================================================
// Variables globales del programa
// ============================================================================

/** true si la variable global existe (aunque valga null). */
bool   vm_global_has(VM* vm, const char* name);
/** Lee una variable global (prestada) o KV_NULL. */
KValue vm_global_get(VM* vm, const char* name);
/** El estado cambió fuera de las variables del script (p. ej. un módulo del
 *  demonio): una ventana vuelve a dibujar la vista. */
void vm_state_changed(VM* vm);
/** Escribe una variable global (retiene `value`) y sube state_version. */
void   vm_global_set(VM* vm, const char* name, KValue value);
/** Sube con cada cambio de las variables globales (0 sin VM): si no ha
 *  cambiado, lo que se calculó con ellas sigue valiendo. */
uint64_t kvm_state_version(const VM* vm);

// ============================================================================
// Dónde está el programa
// ============================================================================

/** La posición de la instrucción que se ejecuta, para vm_where (0 sin VM). */
size_t kvm_position(const VM* vm);
/**
 * Dónde está la instrucción en pc, para los errores: "app.pz:12:" (o
 * "app.pz:12 (in greet):") si la VM tiene información de depuración (un .pz
 * ejecutado directamente), o "[0042]" si no (un .kbc). Escribe en out.
 */
const char* vm_where(VM* vm, size_t pc, char* out, size_t size);

#endif // KINTSUGI_CALLS_H
