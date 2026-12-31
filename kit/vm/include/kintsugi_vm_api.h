/**
 * @file kintsugi_vm_api.h
 * @brief Información, módulos y estado de la VM para los plugins.
 *
 * Los plugins (.so) leen con esto lo que necesitan de la VM sin tocar sus
 * structs internos (VM, scheduler, registro de plugins). El plugin `vm` lo
 * expone a los scripts: vm.info(), vm.modules(), vm.functions(), vm.has(),
 * vm.state().
 *
 * Todo es seguro entre hilos. Las funciones que devuelven KValue dan una
 * referencia nueva (el que llama hace dc_release).
 */
#ifndef KINTSUGI_VM_API_H
#define KINTSUGI_VM_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "DataCore.h"

#ifdef __cplusplus
extern "C" {
#endif

struct VM;

/** Versión de Kintsugi y de esta API (sube si cambian los structs de abajo). */
#define KVM_VERSION     "1.0.0"
#define KVM_API_VERSION 1

// ============================================================================
// Información
// ============================================================================

typedef struct {
    const char* version;       // KVM_VERSION
    int         api_version;   // KVM_API_VERSION
    const char* value_model;   // "KV64" o "ID32"
    const char* platform;      // "linux-x86_64", "linux-aarch64"...
    const char* plugins_dir;   // carpeta de la que se cargan los plugins
    bool        in_daemon;     // la VM es un script instalado en el demonio
} KvmInfo;

/** Datos fijos de la VM (vm puede ser NULL: entonces in_daemon es false). */
void kvm_info(struct VM* vm, KvmInfo* out);

/** ¿Es un script instalado en el demonio? (kfn_outside_daemon además lo dice.) */
bool kvm_in_daemon(struct VM* vm);

/**
 * Ruta del script que ejecuta la VM (la del .pz, absoluta), o NULL si no la
 * tiene (la shell, bytecode sin archivo). Prestada: vale mientras viva la VM.
 */
const char* kvm_script_path(struct VM* vm);

/**
 * La ruta que hay que abrir en `out`: las relativas, desde la carpeta del
 * script (o tal cual, si la VM no tiene archivo). false si no cabe.
 */
bool kvm_path(struct VM* vm, const char* path, char* out, size_t size);

// ============================================================================
// Módulos y funciones de los plugins
// ============================================================================

/** Nombre de un ArgType ("any", "number", "string", "bool", "array", "rest"). */
const char* kvm_arg_type_name(int type);

/** Módulos cargados: [{name, plugin, functions}] ordenados por nombre. */
KValue kvm_modules(void);

/**
 * Funciones de un módulo ("main" para las globales):
 * [{name, description, args: [{name, type, required}]}], o null si el
 * módulo no existe.
 */
KValue kvm_functions(const char* module);

/** ¿Existe la función? "console.log", o "print" para una global. */
bool kvm_has(const char* path);

// ============================================================================
// Estado en vivo
// ============================================================================

typedef struct {
    // De esta VM
    size_t   stack_depth;
    size_t   stack_capacity;
    size_t   call_depth;
    size_t   call_depth_max;
    int      pending_waiters;
    bool     scheduled;        // está en el scheduler (p. ej. en el demonio)
    uint64_t instructions;     // solo si scheduled
    double   cpu_ms;           // solo si scheduled
    double   lifetime_s;       // solo si scheduled
    // Del proceso
    size_t   vm_tasks;         // VMs en el scheduler
    size_t   workers;          // hilos del scheduler
    int      waiters_active;
    uint64_t waiters_completed;
    size_t   memory_kb;        // memoria residente del proceso (0 si no se sabe)
} KvmState;

void kvm_state(struct VM* vm, KvmState* out);

/** kvm_info y kvm_state como objetos (las claves son los nombres de los campos). */
KValue kvm_info_value(struct VM* vm);
KValue kvm_state_value(struct VM* vm);

// ============================================================================
// Memoria raíz (root) del proceso
// ============================================================================
// root guarda lo que comparten todas las VMs del proceso: el contexto
// (variables globales) de cada VM con su nombre y los módulos de los plugins.
// Es la memoria del propio proceso: no pide permiso. Dentro del demonio
// (vm en un script instalado) no vale: allí la memoria de los demás scripts
// se ve con daemon.memory y el permiso memory.read (contraseña de admin).

/** "null", "boolean", "number", "string", "array", "object", "function", "waiter" u "other". */
const char* kvm_value_type(KValue v);

/** Nombres de root con su tipo: [{name, type}]; null dentro del demonio. */
KValue kvm_root_list(struct VM* vm);

/**
 * Valor de root con ese nombre (referencia nueva), o null. Es el mismo
 * objeto, no una copia: si es el contexto de otra VM que corre en otro hilo,
 * leerlo mientras esa VM lo cambia no es seguro.
 */
KValue kvm_root_get(struct VM* vm, const char* name);

/** Pone name = value en root (queda para siempre). false dentro del demonio. */
bool kvm_root_set(struct VM* vm, const char* name, KValue value);

// ============================================================================
// Salida del script: exit(code)
// ============================================================================
// kvm_exit para la VM (no ejecuta nada más, ni siquiera desde vm_call) y
// guarda el código. Quien la ejecuta lo mira al terminar: kintsugictl y
// kintsugiVm salen con él, una ventana se cierra y el demonio solo
// para esa VM.

/** Para la VM con ese código de salida (de la propia VM: no entre hilos). */
void kvm_exit(struct VM* vm, int code);

/** ¿Se llamó a exit? Si code no es NULL, deja allí el código. */
bool kvm_exit_requested(const struct VM* vm, int* code);

// ============================================================================
// Argumentos del script: args()
// ============================================================================

/**
 * Los argumentos para el script (kintsugictl script.pz -- a b): un array de
 * textos. Se pone antes de ejecutar (copia los textos); NULL o 0 los borra.
 */
void kvm_set_script_args(int argc, const char* const* argv);

/** Un array nuevo con los argumentos del script ([] si no hay). */
KValue kvm_script_args(void);

#ifdef __cplusplus
}
#endif

#endif // KINTSUGI_VM_API_H
