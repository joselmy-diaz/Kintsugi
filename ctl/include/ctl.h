// kintsugictl: el cliente de Kintsugi. Casi todo es ctl/ctl.pz (dentro del binario):
// los argumentos, la ayuda, init y qué hay que hacer. Aquí queda en C
// solo lo que no se puede escribir en .pz: compilar y ejecutar scripts,
// abrir los documentos de un plugin, la shell y abrir apps instaladas. ctl.pz lo pide
// con el módulo `ctl` (ctl_module.c) y se hace cuando ctl.pz termina.
#ifndef CTL_H
#define CTL_H

#include <stdbool.h>
#include "DataCore.h"
#include "bytecode.h"

// Lo que pide `ctl.run(path, opciones)`.
typedef struct {
    bool        bytecode_only;   // -i: solo genera el .kbc
    const char* output;          // -o: también guarda el bytecode aquí
    int         argc;            // args() del script
    const char* const* argv;
    const char* control;         // debug: la carpeta por la que se maneja (debugger.h)
} CtlRunOptions;

/**
 * Compila y ejecuta un .pz (o solo genera su .kbc). Si el script llamó a
 * exit(code), *exited queda en true y devuelve ese código (no se ejecuta
 * nada más). Si no: 0 bien, 1 no compila o falta el archivo, 2 sin sus
 * permisos.
 */
int ctl_run_file(const char* path, const CtlRunOptions* options, bool* exited);

/** Abre un archivo con el plugin que dice que lo abre (`opens` en su
 *  descriptor), sin ejecutar ningún script. `options`: las de KFN_PLUGIN_OPEN. */
int ctl_open_document(const char* path, KValue options);

/** Una app instalada (!# app) con sus permisos. Devuelve como ctl_run_file. */
int ctl_run_app(const char* name, int argc, const char* const* argv, bool* exited);

/** Shell interactiva; devuelve el código de salida (el de exit(code), o 0). */
int Shell(KValue thisApp);

/** Registra el módulo `ctl` en root (para ctl.pz y los demás scripts). */
void ctl_module_register(void);

/** La VM de ctl.pz: solo ella puede pedir acciones (ctl.run, ctl.open...). */
void ctl_module_set_cli_vm(void* vm);

/** Hace lo que pidió ctl.pz, en orden. Devuelve el código de salida. */
int ctl_module_run_actions(void);

/** Un archivo de ctl/ (dentro del binario o en KINTSUGI_CTL_DIR); NULL si no está. */
KValue ctl_file_buffer(const char* name);

/**
 * Un programa de ctl/ ya compilado: "ctl" (ctl.pz), "daemon" (daemon.pz, las
 * órdenes del demonio), "dev" (dev.pz: check y test)... El de dentro del binario (NOMBRE.kbc, con las líneas
 * de NOMBRE.kbc.map) o, con KINTSUGI_CTL_DIR, NOMBRE.pz de esa carpeta
 * compilado ahora. Devuelve el bytecode (un buffer propio) o KV_NULL; en
 * *debug, las líneas (o NULL).
 */
KValue ctl_load_program(const char* name, BcDebug** debug);

#endif
