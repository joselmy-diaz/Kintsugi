// `root`: lo que comparten todas las VMs del proceso (módulos, funciones de los
// plugins y las globales de cada VM), con su candado y su versión.
#include "VMInstruction.h"
#include <stdatomic.h>
#include <stdint.h>

KValue root = KV_NULL;

// Candado de lectura/escritura de root (ver VMInstruction.h)
pthread_rwlock_t root_lock = PTHREAD_RWLOCK_INITIALIZER;
_Atomic uint32_t root_version = 1;

void vm_root_put(const char* name, KValue value) {
    if (!name) return;
    // Inmortal: los workers leen root a la vez sin tocar contadores locales.
    dc_make_immortal(value);
    pthread_rwlock_wrlock(&root_lock);
    dc_dict_put(root, name, value);
    atomic_fetch_add_explicit(&root_version, 1, memory_order_release);
    pthread_rwlock_unlock(&root_lock);
}
