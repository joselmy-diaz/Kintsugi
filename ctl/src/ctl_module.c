// El módulo `ctl`: lo que ctl.pz (y cualquier script que ejecute kintsugictl) puede
// pedir a kintsugictl en C. Unas funciones se hacen en el momento (version, logo,
// plugins, compile, files, templates, debug); otras (run, open, shell, app, order, daemon, dev...) solo
// las puede pedir ctl.pz y se hacen cuando termina: así un script nunca
// corre dentro de la VM de ctl.pz y las ventanas se abren en el hilo
// principal, como siempre.
#define _GNU_SOURCE
#include "ctl.h"
#include "confine.h"
#include "ctl_files.h"
#include "logo.h"
#include "vm_runner.h"
#include "plugin_choice.h"
#include "Scanner.h"
#include "Parser.h"
#include "Preprocessor.h"
#include "Modules.h"
#include "MarkupCheck.h"
#include "TokenClassifier.h"
#include "bytecode.h"
#include "config.h"
#include "logging.h"
#include "kintsugi_plugin_api.h"
#include "plugin_info.h"
#include "VMInstruction.h"
#include "kintsugi_vm_api.h"
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// ============================================================================
// Archivos de ctl/
// ============================================================================

// Dentro del binario o, con KINTSUGI_CTL_DIR, en esa carpeta (para cambiar
// ctl.pz sin volver a compilar kintsugictl).
KValue ctl_file_buffer(const char* name) {
    const char* folder = getenv("KINTSUGI_CTL_DIR");
    if (folder && *folder) {
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/%s", folder, name);
        KValue buffer = dc_buffer_new(4096);
        if (dc_buffer_read_file(buffer, path)) return buffer;
        dc_release(buffer);
        return KV_NULL;
    }
    for (size_t i = 0; i < ctl_file_count; i++) {
        if (strcmp(ctl_files[i].name, name) != 0) continue;
        KValue buffer = dc_buffer_new(ctl_files[i].length + 1);
        dc_buffer_write(buffer, ctl_files[i].text, ctl_files[i].length);
        return buffer;
    }
    return KV_NULL;
}

// ctl.pz o daemon.pz ya compilados (ver ctl.h).
KValue ctl_load_program(const char* name, BcDebug** debug) {
    *debug = NULL;
    char file[64];
    const char* folder = getenv("KINTSUGI_CTL_DIR");
    if (!folder || !*folder) {
        snprintf(file, sizeof file, "%s.kbc", name);
        KValue kbc = ctl_file_buffer(file);
        if (kv_is_null(kbc)) return KV_NULL;
        DcBuffer* k = dc_buffer_ptr(kbc);
        BcStruct* bc = deserializeBcMemory(k->buffer, k->head, file);
        dc_release(kbc);
        if (!bc) return KV_NULL;
        KValue copy = dc_buffer_new(bc->buffer->head + 1);
        dc_buffer_write(copy, bc->buffer->buffer, bc->buffer->head);
        freeBcStruct(bc);
        snprintf(file, sizeof file, "%s.kbc.map", name);
        KValue map = ctl_file_buffer(file);
        if (!kv_is_null(map)) {
            DcBuffer* c = dc_buffer_ptr(copy);
            DcBuffer* m = dc_buffer_ptr(map);
            *debug = bcDebugLoadText((const uint8_t*)c->buffer, c->head, (const char*)m->buffer, m->head);
            dc_release(map);
        }
        return copy;
    }
    snprintf(file, sizeof file, "%s.pz", name);
    KValue source = ctl_file_buffer(file);
    if (kv_is_null(source)) return KV_NULL;
    // Con su ruta: ctl.pz importa los otros archivos de la carpeta (./x.pz).
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", folder, file);
    KValue meta = dc_tree_new();
    KValue value = dc_string_new(path);
    dc_dict_put(meta, "file", value);
    dc_release(value);
    scannerAr(meta, source);
    DcBuffer* compiled = parserManage(meta);
    KValue copy = KV_NULL;
    if (compiled) {
        // El bytecode es del compilador: una copia propia, para que el
        // programa pueda compilar otros archivos (ctl.compile) mientras corre.
        copy = dc_buffer_new(compiled->head + 1);
        dc_buffer_write(copy, compiled->buffer, compiled->head);
        *debug = parserTakeDebug();
        parserRelease();
    }
    dc_release(source);
    dc_release(meta);
    return copy;
}

// ============================================================================
// Acciones que pide ctl.pz
// ============================================================================

typedef enum { ACCION_RUN, ACCION_OPEN, ACCION_SHELL, ACCION_APP, ACCION_TOOL, ACCION_ORDER } TipoAccion;

typedef struct {
    TipoAccion tipo;
    char* path;                    // run: el .pz; open: el documento; app: el nombre;
                                   // tool: el programa de ctl/ (daemon, dev, module, plugin);
                                   // order: el programa del complemento
    bool bytecode_only;
    char* output;
    char* route;                   // run: por dónde empieza (KINTSUGI_ROUTE)
    char* control;                 // run: la carpeta del depurador
    char** argv;                   // args() del script, de la app o de la herramienta
    int argc;
    KValue options;                // open: las de KFN_PLUGIN_OPEN
} Accion;

static Accion* g_acciones = NULL;
static size_t g_n_acciones = 0;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static void* g_cli_vm = NULL;

void ctl_module_set_cli_vm(void* vm) { g_cli_vm = vm; }

static bool desde_cli(KContext* ctx, const char* que) {
    if ((void*)kctx_vm(ctx) == g_cli_vm && g_cli_vm) return true;
    LOG_ERROR("kintsugictl.%s can only be used by kintsugictl's own program (ctl.pz)", que);
    return false;
}

static void agregar(Accion a) {
    pthread_mutex_lock(&g_lock);
    Accion* mas = realloc(g_acciones, (g_n_acciones + 1) * sizeof *mas);
    if (mas) {
        g_acciones = mas;
        g_acciones[g_n_acciones++] = a;
    }
    pthread_mutex_unlock(&g_lock);
}

static KValue arg(KValue args, uint32_t i) {
    return dc_is_array(args) && i < dc_array_len(args) ? dc_array_get(args, i) : KV_NULL;
}

static const char* text(KValue args, uint32_t i) {
    KValue v = arg(args, i);
    return dc_is_string(v) ? dc_string_chars(v) : NULL;
}

static const char* opcion_texto(KValue opciones, const char* nombre) {
    KValue v = dc_is_dict(opciones) ? dc_dict_get(opciones, nombre) : KV_NULL;
    return dc_is_string(v) ? dc_string_chars(v) : NULL;
}

static bool opcion_si(KValue opciones, const char* nombre) {
    return dc_is_dict(opciones) && kv_is_true(dc_dict_get(opciones, nombre));
}

static void poner_texto(KValue obj, const char* clave, const char* valor) {
    KValue v = dc_string_new(valor ? valor : "");
    dc_dict_put(obj, clave, v);
    dc_release(v);
}

static char* copia(const char* s) { return s ? strdup(s) : NULL; }

// Un arreglo de textos de .pz a argv (malloc). Lo que no es texto se salta.
static char** copiar_args(KValue lista, int* argc) {
    uint32_t n = dc_is_array(lista) ? dc_array_len(lista) : 0;
    char** argv = calloc(n + 1, sizeof *argv);
    int m = 0;
    for (uint32_t i = 0; argv && i < n; i++) {
        KValue v = dc_array_get(lista, i);
        if (dc_is_string(v)) argv[m++] = strdup(dc_string_chars(v));
    }
    *argc = m;
    return argv;
}

// ctl.run: Runs a .pz when ctl.pz finishes. Options: bytecode (only write the .kbc, -i), output (-o), args (args() of the script), route (where it opens: KINTSUGI_ROUTE), control (folder that drives the debugger)
static KValue ctl_run(KContext* ctx, KValue args, KValue self) {
    (void)self;
    const char* path = text(args, 0);
    if (!desde_cli(ctx, "run") || !path) return KV_FALSE;
    KValue o = arg(args, 1);
    Accion a = { .tipo = ACCION_RUN, .path = strdup(path) };
    a.bytecode_only = opcion_si(o, "bytecode");
    a.output = copia(opcion_texto(o, "output"));
    a.route = copia(opcion_texto(o, "route"));
    a.control = copia(opcion_texto(o, "control"));
    a.argv = copiar_args(dc_is_dict(o) ? dc_dict_get(o, "args") : KV_NULL, &a.argc);
    agregar(a);
    return KV_TRUE;
}

// ctl.open: Opens a file with the plugin that opens it (`opens` in its .plugin) when ctl.pz finishes; false if there is none. Options: theme, width, height, frames, capture, max_fps, check, screen
static KValue ctl_open(KContext* ctx, KValue args, KValue self) {
    (void)self;
    const char* path = text(args, 0);
    if (!desde_cli(ctx, "open") || !path || !plugin_info_opens(path)) return KV_FALSE;
    KValue options = arg(args, 1);
    dc_retain(options);
    agregar((Accion){ .tipo = ACCION_OPEN, .path = strdup(path), .options = options });
    return KV_TRUE;
}

// ctl.shell: Opens the interactive shell when ctl.pz finishes
static KValue ctl_shell(KContext* ctx, KValue args, KValue self) {
    (void)args; (void)self;
    if (!desde_cli(ctx, "shell")) return KV_FALSE;
    agregar((Accion){ .tipo = ACCION_SHELL });
    return KV_TRUE;
}

// ctl.app: Opens an installed app (!# app) with its permissions when ctl.pz finishes; args: args() of the app
static KValue ctl_app(KContext* ctx, KValue args, KValue self) {
    (void)self;
    const char* name = text(args, 0);
    if (!desde_cli(ctx, "app") || !name) return KV_FALSE;
    Accion a = { .tipo = ACCION_APP, .path = strdup(name) };
    a.argv = copiar_args(arg(args, 1), &a.argc);
    agregar(a);
    return KV_TRUE;
}

// ctl.order: Runs an order that a plugin adds (`order` in its .plugin) when ctl.pz finishes; false if there is none with that name. args: its arguments
static KValue ctl_order(KContext* ctx, KValue args, KValue self) {
    (void)self;
    const char* name = text(args, 0);
    if (!desde_cli(ctx, "order") || !name) return KV_FALSE;
    const PluginExtra* e = NULL;
    for (size_t i = 0; (e = plugin_info_order(i)) && strcmp(e->name, name) != 0; i++) { }
    if (!e) return KV_FALSE;
    Accion a = { .tipo = ACCION_ORDER, .path = strdup(e->path) };
    a.argv = copiar_args(arg(args, 1), &a.argc);
    agregar(a);
    return KV_TRUE;
}

// Un programa aparte de ctl/ (daemon.pz, dev.pz), con sus argumentos en args[0].
static KValue pedir_herramienta(KContext* ctx, const char* name, KValue args) {
    if (!desde_cli(ctx, name)) return KV_FALSE;
    Accion a = { .tipo = ACCION_TOOL, .path = strdup(name) };
    a.argv = copiar_args(arg(args, 0), &a.argc);
    agregar(a);
    return KV_TRUE;
}

// ctl.daemon: Runs an order of the daemon (status, install, permissions...) when ctl.pz finishes; args: the order and its arguments
static KValue ctl_daemon(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "daemon", args);
}

// ctl.dev: Runs a development order (check, test) when ctl.pz finishes; args: the order and its arguments
static KValue ctl_dev(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "dev", args);
}

// ctl.access: Runs an order about what other computers can do (list, allow, group...) when ctl.pz finishes; args: the order and its arguments
static KValue ctl_access(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "access", args);
}

// ctl.users: Runs an order about the Linux users of this computer (list, add, lock...) when ctl.pz finishes; args: the order and its arguments
static KValue ctl_users(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "users", args);
}

// ctl.connect: Pairs this computer with the daemon of another one (remote connect) when ctl.pz finishes; args: HOST and its options
static KValue ctl_connect(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "remote_connect", args);
}

// ctl.renew: Renews the certificate of another computer (remote renew) when ctl.pz finishes; args: NAME
static KValue ctl_renew(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "remote_renew", args);
}

// ctl.search: Searches computers to pair, or asks one for a code (remote search, remote ask), when ctl.pz finishes; args: the order and its arguments
static KValue ctl_search(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "remote_search", args);
}

// ctl.terminal: Opens a terminal of another computer (remote terminal) when ctl.pz finishes; args: NAME
static KValue ctl_terminal(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "remote_terminal", args);
}

// ctl.module: Runs an order about modules with folders (allow, serve...) when ctl.pz finishes; args: the order and its arguments
static KValue ctl_module_order(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "module", args);
}

// ctl.plugin: Runs an order about which library gives a module (use, reset...) when ctl.pz finishes; args: the order and its arguments
static KValue ctl_plugin_order(KContext* ctx, KValue args, KValue self) {
    (void)self;
    return pedir_herramienta(ctx, "plugin", args);
}

// ctl.temp_dir: A new empty folder that only you can open, or null. Whoever asks for it deletes it
static KValue ctl_temp_dir(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)args; (void)self;
    const char* base = getenv("XDG_RUNTIME_DIR");
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/kintsugi-XXXXXX", base && *base ? base : "/tmp");
    return n > 0 && (size_t)n < sizeof path && mkdtemp(path) ? dc_string_new(path) : KV_NULL;
}

// ctl.confined: Runs a .kbc in a process that only sees the folders of read and write, and gives its exit code. Options: folder, plugins, read, write, mark, between (a function that stands between the module and who calls it). Without plugins it is not limited (a module of the computer)
static KValue ctl_confined_fn(KContext* ctx, KValue args, KValue self) {
    (void)self;
    const char* path = text(args, 0);
    KValue o = arg(args, 1);
    const char *folder = opcion_texto(o, "folder"), *plugins = opcion_texto(o, "plugins");
    Between between = { .vm = kctx_vm(ctx), .function = dc_dict_get(o, "between"), .mark = opcion_texto(o, "mark") };
    if (!path || !folder || !between.mark) return kv_int(1);
    return kv_int(ctl_confined(path, folder, plugins, dc_dict_get(o, "read"), dc_dict_get(o, "write"), &between));
}

// Solo plugin.pz abre bibliotecas para mirarlas: un script lo haría sin importar ffi.
static bool g_plugin_tool;

// Las órdenes del demonio (daemon.pz) o las de desarrollo (dev.pz): solo se
// cargan ahora (no van en el arranque de kintsugictl). Devuelve como ctl_run_file.
static int run_tool(const char* name, int argc, const char* const* argv, bool* exited) {
    *exited = false;
    g_plugin_tool = strcmp(name, "plugin") == 0;
    BcDebug* debug = NULL;
    KValue copy = ctl_load_program(name, &debug);
    if (kv_is_null(copy)) {
        fprintf(stderr, "❌ kintsugictl: could not load %s.pz (KINTSUGI_CTL_DIR?)\n", name);
        return 1;
    }
    kvm_set_script_args(argc, argv);
    char file[64];
    snprintf(file, sizeof file, "%s.pz", name);
    int code = vm_runner_execute(dc_buffer_ptr(copy), file, debug);
    dc_release(copy);
    if (code >= 0) {
        *exited = true;
        return code;
    }
    return code == VM_RUN_FAILED ? 1 : 0;
}

// Una orden de un complemento: un .pz o un .kbc como cualquier otro, o un programa
// que ocupa el lugar de este. Los dos saben por KINTSUGI_CLI quién los llamó.
static int run_order(const Accion* a, bool* exited) {
    char me[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", me, sizeof me - 1);
    if (n > 0) {
        me[n] = '\0';
        setenv("KINTSUGI_CLI", me, 0);   // si ya está puesta, manda
    }
    const char* dot = strrchr(a->path, '.');
    if (dot && (strcmp(dot, ".pz") == 0 || strcmp(dot, ".kbc") == 0)) {
        CtlRunOptions o = { .argc = a->argc, .argv = (const char* const*)a->argv };
        return ctl_run_file(a->path, &o, exited);
    }
    *exited = true;
    char** argv = calloc((size_t)a->argc + 2, sizeof *argv);
    if (!argv) return 1;
    argv[0] = a->path;
    for (int i = 0; i < a->argc; i++) argv[i + 1] = a->argv[i];
    fflush(NULL);
    execv(a->path, argv);
    fprintf(stderr, "❌ %s: %s (install its plugin again)\n", a->path, strerror(errno));
    free(argv);
    return 1;
}

static void liberar(Accion* a) {
    free(a->path);
    free(a->output);
    free(a->route);
    free(a->control);
    dc_release(a->options);
    for (int i = 0; a->argv && i < a->argc; i++) free(a->argv[i]);
    free(a->argv);
}

int ctl_module_run_actions(void) {
    int status = 0;
    size_t i = 0;
    for (; i < g_n_acciones; i++) {
        Accion* a = &g_acciones[i];
        bool exited = false;
        int r = 0;
        switch (a->tipo) {
        case ACCION_RUN: {
            CtlRunOptions o = { a->bytecode_only, a->output, a->argc, (const char* const*)a->argv, a->control };
            if (a->route) setenv("KINTSUGI_ROUTE", a->route, 1);
            r = ctl_run_file(a->path, &o, &exited);
            break;
        }
        case ACCION_OPEN:
            r = ctl_open_document(a->path, a->options);
            break;
        case ACCION_SHELL:
            r = Shell(KV_NULL);
            exited = true;
            break;
        case ACCION_APP:
            r = ctl_run_app(a->path, a->argc, (const char* const*)a->argv, &exited);
            break;
        case ACCION_ORDER:
            r = run_order(a, &exited);
            break;
        case ACCION_TOOL:
            r = run_tool(a->path, a->argc, (const char* const*)a->argv, &exited);
            break;
        }
        if (exited) {   // exit(code): no se ejecuta nada más
            status = r;
            break;
        }
        if (r > status) status = r;
    }
    for (size_t j = 0; j < g_n_acciones; j++) liberar(&g_acciones[j]);
    free(g_acciones);
    g_acciones = NULL;
    g_n_acciones = 0;
    return status;
}

// ============================================================================
// Funciones que se hacen en el momento
// ============================================================================

// ctl.version: The version of Kintsugi
static KValue ctl_version(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)args; (void)self;
    return dc_string_new(KINTSUGI_VERSION);
}

// ctl.logo: Prints the Kintsugi logo (golden on a terminal)
static KValue ctl_logo(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)args; (void)self;
    fflush(stdout);
    kintsugi_logo(stdout);
    fflush(stdout);
    return KV_NULL;
}

// ctl.debug(true): show the info messages of kintsugictl and of the VM (-d)
static KValue ctl_debug(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)self;
    KValue on = arg(args, 0);
    kintsugi_debug = kv_is_null(on) || kv_is_true(on);
    if (!getenv("VM_LOG_LEVEL")) log_set_level(kintsugi_debug ? LOG_LEVEL_INFO : LOG_LEVEL_ERROR);
    return KV_NULL;
}

// ctl.plugins: The plugins there are and which library gives each module: {config, plugins: [{module, name, file, used, by}]}
static KValue ctl_plugins(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)args; (void)self;
    return plugin_choice_list();
}

// ctl.plugin_inspect: Opens a library (a name or a path) that should give a module: {file, version, description} or {error}. Only for kintsugictl plugin
static KValue ctl_plugin_inspect(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)self;
    const char *module = text(args, 0), *value = text(args, 1);
    return g_plugin_tool && module && value ? plugin_choice_inspect(module, value) : KV_NULL;
}

// Lo que añaden los descriptores a kintsugictl: [{name, path, summary}]
static KValue extras(const PluginExtra* (*get)(size_t)) {
    KValue list = dc_array_new(4);
    const PluginExtra* e;
    for (size_t i = 0; (e = get(i)); i++) {
        KValue one = dc_tree_new();
        poner_texto(one, "name", e->name);
        poner_texto(one, "path", e->path);
        poner_texto(one, "summary", e->summary);
        dc_array_push(list, one);
        dc_release(one);
    }
    return list;
}

// ctl.confined_plugins: The plugins that a module limited to its folders can use (`confined yes` in their .plugin): their names
static KValue ctl_confined_plugins(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)args; (void)self;
    KValue list = dc_array_new(4);
    for (size_t i = 0; i < plugin_info_count(); i++) {
        const PluginInfo* info = plugin_info(i);
        if (!info->confined || info->shadowed) continue;
        KValue name = dc_string_new(info->module);
        dc_array_push(list, name);
        dc_release(name);
    }
    return list;
}

// ctl.orders: The orders that plugins add (`order` in their .plugin): [{name, path, summary}]
static KValue ctl_orders(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)args; (void)self;
    return extras(plugin_info_order);
}

// ctl.templates: The templates that plugins add to kintsugictl init (`template` in their .plugin): [{name, path, summary}]
static KValue ctl_templates(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)args; (void)self;
    return extras(plugin_info_template);
}

// ctl.files: Files of kintsugictl's own folder (ctl/) that start with a prefix: [{name, text}] ("template/" is what kintsugictl init creates)
static KValue ctl_files_fn(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)self;
    const char* prefijo = text(args, 0);
    if (!prefijo) prefijo = "";
    size_t largo = strlen(prefijo);
    KValue lista = dc_array_new(ctl_file_count ? ctl_file_count : 1);
    for (size_t i = 0; i < ctl_file_count; i++) {
        if (strncmp(ctl_files[i].name, prefijo, largo) != 0) continue;
        KValue buffer = ctl_file_buffer(ctl_files[i].name);   // KINTSUGI_CTL_DIR manda
        if (kv_is_null(buffer)) continue;
        DcBuffer* b = dc_buffer_ptr(buffer);
        KValue f = dc_tree_new();
        KValue v = dc_string_new(ctl_files[i].name);
        dc_dict_put(f, "name", v);
        dc_release(v);
        char* contenido = strndup((const char*)b->buffer, b->head);
        v = dc_string_new(contenido ? contenido : "");
        free(contenido);
        dc_dict_put(f, "text", v);
        dc_release(v);
        dc_release(buffer);
        dc_array_push(lista, f);
        dc_release(f);
    }
    return lista;
}

// ctl.compile: Compiles a .pz without running it: {ok, warnings, permissions: [{permission, scope}], app, module, connects: [{module, path}], project, title, icon, files, dev, sources, window, people}. Options: output (also write its .kbc there), place (KINTSUGI_PLACE while it compiles), markup (true: also check what is written in the tags; the result has markup: [files with errors]). If it does not compile: ok false, file and sources (what was read)
static KValue ctl_compile(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)self;
    const char* path = text(args, 0);
    KValue o = arg(args, 1);
    const char* output = opcion_texto(o, "output");
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_FALSE);
    char real_path[PATH_MAX];
    if (!path || !realpath(path, real_path)) {
        fprintf(stderr, "❌ ctl.compile: %s does not exist\n", path ? path : "(no path)");
        return r;
    }
    KValue meta = dc_tree_new();
    poner_texto(meta, "file", real_path);
    KValue source = dc_buffer_new(4096);
    if (!dc_buffer_read_file(source, real_path)) {
        fprintf(stderr, "❌ Could not read %s\n", real_path);
        dc_release(source);
        dc_release(meta);
        return r;
    }
    size_t warnings = token_report_warnings();
    scannerAr(meta, source);
    const char* place = opcion_texto(o, "place");
    char* before = place && getenv("KINTSUGI_PLACE") ? strdup(getenv("KINTSUGI_PLACE")) : NULL;
    if (place) setenv("KINTSUGI_PLACE", place, 1);
    bool markup = dc_is_dict(o) && kv_is_true(dc_dict_get(o, "markup"));
    markup_check_enable(markup);   // y olvida los de la anterior
    DcBuffer* bytecode = parserManage(meta);
    markup_check_enable(false);
    if (before) setenv("KINTSUGI_PLACE", before, 1);
    else if (place) unsetenv("KINTSUGI_PLACE");
    free(before);
    dc_dict_put(r, "warnings", kv_int((int64_t)(token_report_warnings() - warnings)));
    bool ok = bytecode != NULL;
    KValue fuentes = dc_array_new(4);   // todo lo que se leyó, también si no compila
    for (size_t i = 0; i <= modules_source_count(); i++) {
        KValue v = dc_string_new(i ? modules_source(i - 1) : real_path);
        dc_array_push(fuentes, v);
        dc_release(v);
    }
    dc_dict_put(r, "sources", fuentes);
    dc_release(fuentes);
    poner_texto(r, "file", real_path);
    if (markup) {
        dc_dict_put(r, "markup", markup_check_files());
    }
    if (ok && output && !parserSaveKbc(output)) {
        fprintf(stderr, "❌ Could not save the bytecode in %s\n", output);
        ok = false;
    }
    if (ok) {
        KValue permisos = dc_array_new(4);
        for (size_t i = 0; i < preprocessorPermisoCount(); i++) {
            const char* alcance = "";
            const char* permiso = preprocessorPermiso(i, &alcance);
            KValue p = dc_tree_new();
            poner_texto(p, "permission", permiso);
            poner_texto(p, "scope", alcance);
            dc_array_push(permisos, p);
            dc_release(p);
        }
        dc_dict_put(r, "permissions", permisos);
        dc_release(permisos);
        KValue conecta = dc_array_new(4);
        for (size_t i = 0; i < modules_connect_count(); i++) {
            KValue c = dc_tree_new();
            poner_texto(c, "module", modules_connect_module(i));
            poner_texto(c, "path", modules_connect_path(i));
            dc_array_push(conecta, c);
            dc_release(c);
        }
        dc_dict_put(r, "connects", conecta);
        dc_release(conecta);
        dc_dict_put(r, "app", kv_bool(preprocessorIsApp()));
        dc_dict_put(r, "module", kv_bool(preprocessorIsModule()));
        poner_texto(r, "project", modules_project_file());
        poner_texto(r, "title", modules_app_name());   // !# name y !# icon de project.pz
        poner_texto(r, "icon", modules_app_icon());
        KValue archivos = dc_array_new(4);
        for (size_t i = 0; i < modules_app_file_count(); i++) {
            KValue v = dc_string_new(modules_app_file(i));
            dc_array_push(archivos, v);
            dc_release(v);
        }
        dc_dict_put(r, "files", archivos);
        dc_release(archivos);
        poner_texto(r, "dev", modules_dev_mode());
        dc_dict_put(r, "window", kv_bool(modules_uses_window()));
        dc_dict_put(r, "people", kv_bool(modules_has_people()));
        dc_dict_put(r, "ok", KV_TRUE);
    }
    if (bytecode) parserRelease();
    dc_release(source);
    dc_release(meta);
    return r;
}

// ============================================================================
// Registro
// ============================================================================

static void poner_funcion(KValue modulo, const char* nombre, DcFun f) {
    KValue fn = dc_function_new(f);
    dc_make_immortal(fn);
    dc_dict_put(modulo, nombre, fn);
    dc_release(fn);
}

void ctl_module_register(void) {
    KValue m = dc_tree_new();
    poner_funcion(m, "version", ctl_version);
    poner_funcion(m, "logo", ctl_logo);
    poner_funcion(m, "debug", ctl_debug);
    poner_funcion(m, "plugins", ctl_plugins);
    poner_funcion(m, "plugin_inspect", ctl_plugin_inspect);
    poner_funcion(m, "plugin", ctl_plugin_order);
    poner_funcion(m, "files", ctl_files_fn);
    poner_funcion(m, "confined_plugins", ctl_confined_plugins);
    poner_funcion(m, "orders", ctl_orders);
    poner_funcion(m, "templates", ctl_templates);
    poner_funcion(m, "order", ctl_order);
    poner_funcion(m, "compile", ctl_compile);
    poner_funcion(m, "run", ctl_run);
    poner_funcion(m, "open", ctl_open);
    poner_funcion(m, "shell", ctl_shell);
    poner_funcion(m, "app", ctl_app);
    poner_funcion(m, "daemon", ctl_daemon);
    poner_funcion(m, "dev", ctl_dev);
    poner_funcion(m, "access", ctl_access);
    poner_funcion(m, "users", ctl_users);
    poner_funcion(m, "connect", ctl_connect);
    poner_funcion(m, "renew", ctl_renew);
    poner_funcion(m, "search", ctl_search);
    poner_funcion(m, "terminal", ctl_terminal);
    poner_funcion(m, "module", ctl_module_order);
    poner_funcion(m, "temp_dir", ctl_temp_dir);
    poner_funcion(m, "confined", ctl_confined_fn);
    vm_root_put("ctl", m);
    dc_release(m);
}
