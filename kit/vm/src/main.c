#include <stdlib.h>
#include <pthread.h>
#include <stdio.h>
#include <stdbool.h>
#include <time.h>
#include <signal.h>
#include "config.h"
#include "VMInstruction.h"
#include "DataCore.h"
#include "waiter.h"
#include "scheduler.h"
#include "logging.h"
#include "plugin_autoload.h"
#include "kintsugi_vm_api.h"


#include <string.h>
#include <stdlib.h>

static char* basename_no_ext(const char* name){
    const char* base = name;
    const char* slash = strrchr(name, '/');
    if (slash) base = slash + 1;

    const char* dot = strrchr(base, '.');
    size_t len = dot ? (size_t)(dot - base) : strlen(base);

    char* out = malloc(len + 1);
    if (!out) return NULL;

    memcpy(out, base, len);
    out[len] = '\0';
    return out;
}



static void ayuda(void) {
    printf("Usage:\n"
           "  kintsugiVm FILE.kbc...      run the bytecode and exit\n"
           "  kintsugiVm FILE.kbc -- ARGS arguments for the script (args())\n"
           "\n"
           "The daemon is another program: kintsugid (kintsugid --help).\n");
}

int main(int argc, char* argv[]) {
    log_init();
    
    if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
        ayuda();
        return argc < 2 ? 2 : 0;
    }

    // Inicializar sistema básico
    root = dc_tree_new();

    LOG_INFO("Loading plugins...");
    plugin_load_all_directories();   // KINTSUGI_PLUGIN_PATH y PLUGINS_DIR

    // Modo directo: ejecutar los archivos y terminar (1 si alguno falló)
    int status = 0;
    {
        LOG_INFO("⚡ Kintsugi VM v1.0 - direct mode");
        
        // Lo que va detrás de -- es para el script: args().
        int files_end = argc;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--")) {
                files_end = i;
                kvm_set_script_args(argc - i - 1, (const char* const*)argv + i + 1);
                break;
            }
        }

        // Cargar y ejecutar el archivo especificado
        for (int i = 1; i < files_end; i++) {
            const char* filepath = argv[i];
            LOG_INFO("Loading: %s", filepath);
            
            char* vm_name = basename_no_ext(filepath);
            VM* vm = createVm(vm_name, filepath, false);
            free(vm_name);
            
            if (vm && vm->bytecode) {
                LOG_INFO("Bytecode loaded");
                
                // Ejecutar la VM
                vm_collect_enable();
                vm_run(vm);
                LOG_INFO("Run finished. Stack depth: %zu", vm->sp);
                // exit(code): el proceso sale con él, sin ejecutar los demás archivos.
                int code;
                if (kvm_exit_requested(vm, &code)) return code;
                if (vm->failed) status = 1;
            } else {
                LOG_ERROR("Could not load %s", filepath);
                status = 1;
            }
        }
        
        // Cleanup y salir
        LOG_INFO("\n✅ Run completed.\n");
    }
    return status;
}
