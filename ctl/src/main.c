// kintsugictl: arranca la VM y ejecuta ctl/ctl.pz (dentro del binario) con los
// argumentos. ctl.pz decide qué hacer y lo pide con el módulo `ctl`; lo que
// necesita C (ejecutar scripts, abrir documentos, la shell, apps instaladas) se
// hace aquí cuando ctl.pz termina (ctl_module.c).
#include "ctl.h"
#include "vm_runner.h"
#include "plugin_choice.h"
#include "logging.h"
#include "kintsugi_vm_api.h"
#include "demonio/ejecucion.h"
#include "parent_watch.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Ejecuta ctl.pz. Devuelve el código de exit(code) si lo llamó, -1 si
// terminó solo (entonces se hace lo que pidió) y 1 si no se pudo cargar.
static int run_cli(void) {
    BcDebug* debug = NULL;
    KValue copy = ctl_load_program("ctl", &debug);
    if (kv_is_null(copy)) {
        fprintf(stderr, "❌ kintsugictl: could not load ctl.pz (KINTSUGI_CTL_DIR?)\n");
        return 1;
    }
    DcBuffer* bytecode = dc_buffer_ptr(copy);
    bytecode->tail = 0;

    int code = -1;
    VM* vm = vm_runner_create(bytecode, "ctl.pz");
    if (vm) {
        vm->bytecode->debug = debug;
        ctl_module_set_cli_vm(vm);
        vm_run(vm);
        kvm_exit_requested(vm, &code);
        ctl_module_set_cli_vm(NULL);
        vm_runner_destroy(vm);
    } else {
        bcDebugFree(debug);
        code = 1;
    }
    dc_release(copy);
    return code;
}

int main(int argc, char const* argv[]) {
    // Un proceso de vm.run escribe por líneas: si se le mata, lo que ya
    // escribió le llega al que lo lanzó (con un búfer entero se perdería).
    // Y si muere quien lo lanzó, termina también.
    if (getenv("KINTSUGI_RUN_CHILD")) {
        setvbuf(stdout, NULL, _IOLBF, 0);
        parent_watch_start();
    }
    // --use va antes que nada: decide qué plugins se cargan al iniciar la VM.
    argc = plugin_choice_flags(argc, argv);
    if (argc < 0) return 1;
    // Sin -d solo se ven los errores; VM_LOG_LEVEL, si está definida, manda.
    log_init();
    if (!getenv("VM_LOG_LEVEL")) log_set_level(LOG_LEVEL_ERROR);

    if (!plugin_choice_apply()) return 1;
    vm_runner_init();
    ctl_module_register();
    kvm_set_script_args(argc - 1, argv + 1);   // args() de ctl.pz
    int code = run_cli();
    if (code < 0) code = ctl_module_run_actions();
    kdemonio_fin();
    fflush(stdout);
    return code;
}
