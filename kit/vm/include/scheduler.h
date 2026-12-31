#ifndef KINTSUGI_VM_SCHEDULER_H
#define KINTSUGI_VM_SCHEDULER_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "VMInstruction.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VM_TASK_READY = 0,
    VM_TASK_WAITING,
    VM_TASK_HALTED
} VMTaskState;

void vm_scheduler_init(size_t max_tasks, size_t quantum);
void vm_scheduler_attach(VM* vm, const char* label);
void vm_scheduler_shutdown(void);

/**
 * Quita una VM del scheduler y espera a que ningún worker la esté
 * ejecutando. Después el que llama puede liberarla (si no tiene waiters
 * pendientes). Devuelve false si la VM no estaba.
 */
bool vm_scheduler_detach(VM* vm);

/** Datos de una tarea para el estado del demonio. */
typedef struct {
    VMTaskState state;
    uint64_t    instructions;
    double      cpu_ms;        // tiempo ejecutando
    double      lifetime_s;    // desde que se añadió
} VmTaskInfo;

/** Rellena info con los datos de la VM. false si no está en el scheduler. */
bool vm_scheduler_info(VM* vm, VmTaskInfo* info);

/** VMs en el scheduler y hilos que las ejecutan (cualquiera puede ser NULL). */
void vm_scheduler_counts(size_t* tasks, size_t* workers);

/**
 * Ejecuta fn(vm, ud) en este hilo con la VM tomada entre dos cuantos, como
 * si fuera un worker: mientras dura, ningún worker la ejecuta, y lo que fn
 * escriba en ella lo ve el siguiente worker que la tome. Sirve para leer y
 * cambiar sus variables desde fuera (memoria del demonio, depurador).
 * Devuelve 1 si se ejecutó, 0 si la VM no está en el scheduler y -1 si no se
 * pudo tomar en timeout_ms (un cuanto que no termina: una llamada que
 * bloquea). No llamarla desde el hilo que ejecuta esa misma VM.
 */
int vm_scheduler_with(VM* vm, int timeout_ms, void (*fn)(VM* vm, void* ud), void* ud);

/** Sin estadísticas por stdout al cerrar (el demonio no escribe en stdout). */
void vm_scheduler_set_quiet(bool quiet);

#ifdef __cplusplus
}
#endif

#endif /* KINTSUGI_VM_SCHEDULER_H */
