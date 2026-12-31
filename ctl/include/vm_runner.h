#ifndef VM_RUNNER_H
#define VM_RUNNER_H

#include <stdbool.h>
#include "DataCore.h"
#include "VMInstruction.h"
#include "bytecode.h"
#include "kintsugi_vm_api.h"

/**
 * @file vm_runner.h
 * @brief Ejecuta en el cliente el bytecode de los scripts (y de la shell).
 */

/**
 * Modo depuración (-d / --debug): muestra los mensajes de información del
 * ctl y de la VM. Sin él solo se ven la salida del programa y los errores.
 */
extern bool kintsugi_debug;

/** Inicia la VM (root, plugins, scheduler y waiters). Solo la primera vez hace algo. */
void vm_runner_init(void);

/** Crea una VM con el bytecode dado (el buffer sigue siendo del que llama). */
VM* vm_runner_create(DcBuffer* bufferBc, const char* name);

/** Libera una VM creada con vm_runner_create. */
void vm_runner_destroy(VM* vm);

/**
 * Crea la VM, ejecuta el bytecode, espera a los waiters y la libera. debug
 * (puede ser NULL) es la información de depuración del compilador: pasa a
 * ser de la VM (los errores dicen archivo:línea). Devuelve el código de
 * exit(code) si el script lo llamó; si terminó solo, VM_RUN_DONE, o
 * VM_RUN_FAILED si tuvo algún error de ejecución (el proceso sale con 1).
 */
#define VM_RUN_DONE   (-1)
#define VM_RUN_FAILED (-2)
int vm_runner_execute(DcBuffer* bufferBc, const char* name, BcDebug* debug);

#endif // VM_RUNNER_H
