#include "vm_runner.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "logging.h"
#include "scheduler.h"
#include "debugger.h"
#include "waiter.h"
#include "plugin_autoload.h"
#include "Parser.h"

// Variables globales de la VM - definidas en el core de Kintsugi
// root: Contexto global que contiene todas las variables y funciones
extern KValue root;

bool kintsugi_debug = false;

// Mensajes del ctl que solo se muestran con -d.
#define DEBUG_PRINT(...) do { if (kintsugi_debug) printf(__VA_ARGS__); } while (0)

static bool vm_runner_initialized = false;

// Para los avisos del compilador: ¿existe `name` fuera del programa? (en
// root, como las funciones de main y el módulo ctl, o en un plugin de primer
// uso, como fs). Es lo que mira LOAD_VAR al ejecutar.
static bool known_global(const char* name) {
    KValue v = kvm_root_get(NULL, name);
    bool found = !kv_is_null(v);
    dc_release(v);
    return found || plugin_autoload_offers(name);
}

void vm_runner_init(void) {
    if (vm_runner_initialized) return;
    log_init();
    LOG_INFO("Starting the VM...");
    if (kv_is_null(root)) root = dc_tree_new();

    LOG_INFO("Loading system plugins...");
    plugin_load_all_directories();   // KINTSUGI_PLUGIN_PATH y PLUGINS_DIR

    vm_scheduler_init(10, 64);  // max 10 VMs, quantum 64
    LOG_INFO("Multi-thread scheduler started");
    waiter_system_init();
    LOG_INFO("Waiter system started");
    parserSetKnownGlobal(known_global);
    vm_collect_enable();
    vm_runner_initialized = true;
}


VM* vm_runner_create(DcBuffer* bufferBc, const char* name) {
    if (!bufferBc) {
        LOG_ERROR("Invalid bytecode buffer");
        return NULL;
    }
    if (!name) name = "script";
    BcStruct* bc = calloc(1, sizeof *bc);
    VM* vm = bc ? createVm(name, name, true) : NULL;   // true: sin un .kbc que cargar
    if (!vm) {
        printf("❌ Could not allocate memory for the VM\n");
        free(bc);
        return NULL;
    }
    bc->buffer = bufferBc;
    bc->buffer_obj = KV_NULL;   // el buffer es del que llama
    bc->filename = name;
    bc->header = dc_tree_new();
    dc_dict_put(bc->header, "type", kv_int(TYPE_PIECE));
    vm->type = TYPE_VM;
    vm->bytecode = bc;
    return vm;
}

/**
 * @brief Libera los recursos de una VM
 *
 * El BcStruct es de vm_runner_create (su buffer es del que llamó: buffer_obj
 * es KV_NULL); con él se van sus cachés y las líneas.
 */
void vm_runner_destroy(VM* vm) { vm_destroy(vm); }

int vm_runner_execute(DcBuffer* bufferBc, const char* name, BcDebug* debug) {
    if (!bufferBc) {
        printf("No bytecode to run\n");
        bcDebugFree(debug);
        return -1;
    }
    VM* vm = vm_runner_create(bufferBc, name);
    if (!vm) {
        bcDebugFree(debug);
        return -1;
    }
    vm->bytecode->debug = debug;

    DEBUG_PRINT("🚀 Running bytecode (%zu bytes)...\n", bufferBc->head);
    debugger_attach(vm);
    vm_run(vm);
    DEBUG_PRINT("✅ Run finished\n");
    int code = vm->failed ? VM_RUN_FAILED : VM_RUN_DONE;
    kvm_exit_requested(vm, &code);
    debugger_end(code == VM_RUN_FAILED ? 1 : code == VM_RUN_DONE ? 0 : code);
    // Los waiters que queden se cancelan al destruirla (antes se esperaban
    // hasta 5 s aunque nadie pudiera leer su resultado: para eso está await).
    vm_runner_destroy(vm);
    return code;
}
