// Lo que kintsugictl hace en C cuando ctl.pz lo pide: compilar y ejecutar un .pz,
// abrir un documento de un plugin y abrir una app instalada (ctl.h).
#define _GNU_SOURCE
#include "ctl.h"
#include "vm_runner.h"
#include "debugger.h"
#include "Scanner.h"
#include "Parser.h"
#include "Preprocessor.h"
#include "Modules.h"
#include "bytecode.h"
#include "demonio/ejecucion.h"
#include "kintsugi_vm_api.h"
#include "plugin_autoload.h"
#include "plugin_info.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Los !# permission del script que se acaba de compilar: se piden al demonio
// solo para esta ejecución (y se comprueba que sus módulos estén en marcha).
static bool pedir_permisos(const char* path) {
    size_t n = preprocessorPermisoCount();
    size_t nm = modules_connect_count();
    KPermisoPedido* permisos = calloc(n ? n : 1, sizeof *permisos);
    KModuloConectado* modulos = calloc(nm ? nm : 1, sizeof *modulos);
    if (!permisos || !modulos) {
        free(permisos);
        free(modulos);
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const char* alcance = "";
        permisos[i].permiso = preprocessorPermiso(i, &alcance);
        permisos[i].alcance = alcance ? alcance : "";
    }
    for (size_t i = 0; i < nm; i++) {
        modulos[i].modulo = modules_connect_module(i);
        modulos[i].ruta = modules_connect_path(i);
    }
    bool ok = kdemonio_pedir_permisos(path, permisos, n, modulos, nm);
    free(permisos);
    free(modulos);
    return ok;
}

// Con KINTSUGI_APP_DIR sus rutas relativas empiezan en esa carpeta, como en una app
// instalada: un módulo con carpetas (ctl_confined) o el programa de un servidor web.
static void script_name(const char* real_path, char* out, size_t size) {
    const char *folder = getenv("KINTSUGI_APP_DIR"), *name = strrchr(real_path, '/');
    if (folder && *folder && name) snprintf(out, size, "%s%s", folder, name);
    else snprintf(out, size, "%s", real_path);
    unsetenv("KINTSUGI_APP_DIR");
}

// Un .kbc ya compilado (kintsugictl x.kbc): sin compilar ni pedir permisos,
// como kintsugiVm (los permisos los comprueba el demonio). Con x.kbc.map, los
// errores dicen la línea.
static int run_kbc(const char* real_path, const CtlRunOptions* options, bool* exited) {
    if (options->bytecode_only || (options->output && *options->output)) {
        fprintf(stderr, "❌ %s is already bytecode (-i and -o are for .pz files)\n", real_path);
        return 1;
    }
    BcStruct* bc = deserializeBc(real_path);
    if (!bc) {
        fprintf(stderr, "❌ could not load %s (made by another version? compile it again)\n", real_path);
        return 1;
    }
    BcDebug* debug = bc->debug;   // deserializeBc ya leyó el .map, si lo hay
    bc->debug = NULL;
    kvm_set_script_args(options->argc, options->argv);
    char script[PATH_MAX * 2];
    script_name(real_path, script, sizeof script);
    int code = vm_runner_execute(bc->buffer, script, debug);
    freeBcStruct(bc);
    if (code >= 0) {
        *exited = true;
        return code;
    }
    return code == VM_RUN_FAILED ? 1 : 0;
}

static bool ends_with(const char* s, const char* end) {
    size_t a = strlen(s), b = strlen(end);
    return a >= b && strcmp(s + a - b, end) == 0;
}

int ctl_run_file(const char* path, const CtlRunOptions* options, bool* exited) {
    *exited = false;
    char real_path[PATH_MAX];
    if (!realpath(path, real_path)) {
        if (errno == ENOENT) fprintf(stderr, "Error: the file %s does not exist\n", path);
        else fprintf(stderr, "Error: cannot access the file %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (access(real_path, R_OK) != 0) {
        fprintf(stderr, "Error: no read permission for the file %s\n", real_path);
        return 1;
    }
    if (options->control && !debugger_open(options->control)) return 1;
    if (ends_with(real_path, ".kbc")) return run_kbc(real_path, options, exited);
    KValue metaData = dc_tree_new();
    KValue file = dc_string_new(real_path);
    dc_dict_put(metaData, "file", file);
    dc_release(file);
    KValue source = dc_buffer_new(4096);
    if (!dc_buffer_read_file(source, real_path)) {
        fprintf(stderr, "Error: could not read %s\n", real_path);
        dc_release(source);
        dc_release(metaData);
        return 1;
    }
    scannerAr(metaData, source);
    DcBuffer* bytecode = parserManage(metaData);
    int status = 0;
    if (!bytecode) {
        status = 1;   // no compila: los errores ya se mostraron
    } else if (options->bytecode_only) {
        // -i: guardar el bytecode (archivo.pz.kbc o -o) y su .map, sin ejecutar.
        char out_name[PATH_MAX];
        if (options->output && *options->output) snprintf(out_name, sizeof out_name, "%s", options->output);
        else snprintf(out_name, sizeof out_name, "%s.kbc", real_path);
        if (parserSaveKbc(out_name)) {
            printf("Bytecode file generated: %s\n", out_name);
        } else {
            fprintf(stderr, "❌ Error: could not save the bytecode in %s\n", out_name);
            status = 1;
        }
    } else if (preprocessorPermisoCount() > 0 && !pedir_permisos(real_path)) {
        status = 2;   // declara !# permission y no se concedieron: no se ejecuta
    } else {
        // Con -o se guarda también el bytecode (sin -o, nada en disco).
        if (options->output && *options->output && !parserSaveKbc(options->output))
            fprintf(stderr, "❌ Error: could not save the bytecode in %s\n", options->output);
        kvm_set_script_args(options->argc, options->argv);
        // El bytecode es del compilador: se copia y se suelta antes de
        // ejecutar, porque el script puede compilar otro (ctl.compile).
        // Con la tabla de líneas (solo en memoria; el .kbc no la lleva).
        KValue copy = dc_buffer_new(bytecode->head + 1);
        dc_buffer_write(copy, bytecode->buffer, bytecode->head);
        BcDebug* debug = parserTakeDebug();
        parserRelease();
        bytecode = NULL;
        char script[PATH_MAX * 2];
        script_name(real_path, script, sizeof script);
        int code = vm_runner_execute(dc_buffer_ptr(copy), script, debug);
        dc_release(copy);
        if (code >= 0) {
            *exited = true;
            status = code;
        } else if (code == VM_RUN_FAILED) {
            status = 1;
        }
    }
    if (bytecode) parserRelease();
    dc_release(source);
    dc_release(metaData);
    return status;
}

int ctl_open_document(const char* path, KValue options) {
    char real_path[PATH_MAX];
    if (!realpath(path, real_path)) {
        fprintf(stderr, "Error: the file %s does not exist\n", path);
        return 1;
    }
    const PluginInfo* info = plugin_info_opens(real_path);
    KPluginOpen open = info ? (KPluginOpen)plugin_autoload_symbol(info->module, KFN_PLUGIN_OPEN_SYMBOL) : NULL;
    if (!open) {
        char library[PATH_MAX];
        if (!info) fprintf(stderr, "❌ %s: no plugin installed opens this file\n", real_path);
        else if (!plugin_autoload_offers(info->module) && !plugin_find_library(info->name, library, sizeof library))
            fprintf(stderr, "❌ %s: the plugin %s is not installed: %s does not exist\n", real_path, info->module, library);
        else fprintf(stderr, "❌ %s: the plugin %s could not be opened, or it does not open files\n", real_path, info->module);
        return 1;
    }
    return open(real_path, options);
}

int ctl_run_app(const char* name, int argc, const char* const* argv, bool* exited) {
    *exited = false;
    size_t len = 0;
    char ruta_pz[PATH_MAX + 80];
    char* datos = kdemonio_abrir_app(name, &len, ruta_pz, sizeof ruta_pz);
    if (!datos) return 1;
    char ruta_kbc[PATH_MAX + 80];
    snprintf(ruta_kbc, sizeof ruta_kbc, "%.*s.kbc", (int)(strlen(ruta_pz) - 3), ruta_pz);
    BcStruct* bc = deserializeBcMemory(datos, len, ruta_kbc);
    free(datos);
    if (!bc) {
        fprintf(stderr, "✖ could not load %s (install it again)\n", ruta_kbc);
        return 1;
    }
    kvm_set_script_args(argc, argv);
    // La clase de sus ventanas es el nombre de su entrada del menú
    // (ctl/menu.pz): así el escritorio les pone su icono.
    char window_class[NAME_MAX];
    snprintf(window_class, sizeof window_class, "kintsugi-%s", name);
    setenv("KINTSUGI_WINDOW_CLASS", window_class, 1);
    // Sus rutas relativas empiezan en la copia de sus archivos (!# files,
    // ctl/app_files.pz). El nombre del archivo no cambia: es su identidad.
    const char* carpeta = getenv("KINTSUGI_APP_DIR");
    char script[PATH_MAX + 80];
    if (carpeta && *carpeta) snprintf(script, sizeof script, "%s/%s.pz", carpeta, name);
    else snprintf(script, sizeof script, "%s", ruta_pz);
    unsetenv("KINTSUGI_APP_DIR");
    int code = vm_runner_execute(bc->buffer, script, NULL);   // de un .kbc: sin tabla de líneas
    freeBcStruct(bc);
    if (code >= 0) {
        *exited = true;
        return code;
    }
    return code == VM_RUN_FAILED ? 1 : 0;
}
