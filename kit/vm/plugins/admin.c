// Plugin admin: lo nativo para administrar el demonio desde un programa .pz
// (las órdenes del demonio de kintsugictl, ctl/daemon.pz). Hay que
// importarlo (!# import "admin") y no vale en los scripts del demonio.
//
//   admin.request(línea, {timeout})   una orden del protocolo del demonio
//   admin.follow(nombre)              el registro en vivo hasta Ctrl+C
//   admin.agent(on)                   pkttyagent: polkit pregunta aquí
//   admin.installer(args, {pz, kbc, output, root})   kintsugi-installer (pkexec)
//   admin.installed_permissions(nombre)        los del token instalado
//   admin.permission(permiso, alcance)         validar y describir
//   admin.pair_code()                 un código al azar para emparejar otro equipo
//   admin.valid_name(n), admin.reserved_name(n)
//   admin.file_hash(path)              su SHA-256, o null si no se puede leer
//   admin.directives(path)            lo que el demonio entiende de un .pz: {app, module, unknown}
//   admin.paths()                     carpetas de datos (y si son de prueba)
//   admin.remote_tokens()             los tokens remotos guardados
//   admin.remote_check(url, token, ca)   probar una pasarela con un token
//   admin.pair, admin.pair_request, admin.nearby, admin.remote_saved, admin.remote_save, admin.remote_renew, admin.remote_terminal   admin_pair.c
//   admin.run_app(nombre, args, carpeta)   se convierte en `kintsugictl --app NOMBRE`
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>
#include "config.h"
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "logging.h"
#include "utils/json.h"
#include "demonio/codigo.h"
#include "demonio/cliente.h"
#include "demonio/ejecucion.h"
#include "demonio/rutas.h"
#include "demonio/acceso.h"
#include "demonio/cuentas.h"
#include "demonio/token.h"
#include "remoto.h"
#include "guardados.h"

KFN_PLUGIN_NAME("admin");
KFN_PLUGIN_VERSION("0.1.0");
KFN_PLUGIN_DESC("Daemon administration for the demonio tool: protocol, installer and polkit");

#ifndef KINTSUGI_PREFIJO
#define KINTSUGI_PREFIJO "/usr/local"
#endif

// No en los scripts del demonio: administrar es cosa de quien está en la terminal.

static KValue desde_json(const char* json) {
    KValue v;
    if (!json || !json_parse(json, strlen(json), &v, NULL, 0)) return KV_NULL;
    return v;
}

static KValue fallo(const char* error, bool sin_demonio) {
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_FALSE);
    kfn_put(r, "error", dc_string_new(error ? error : "the daemon could not do it"));
    if (sin_demonio) dc_dict_put(r, "unavailable", KV_TRUE);
    return r;
}

// ============================================================================
// Peticiones al demonio (una conexión que se reutiliza)
// ============================================================================

static KConexion* g_conexion = NULL;
static pthread_mutex_t g_conexion_lock = PTHREAD_MUTEX_INITIALIZER;

static void cerrar_conexion(void) {
    pthread_mutex_lock(&g_conexion_lock);
    if (g_conexion) kcliente_cerrar(g_conexion);
    g_conexion = NULL;
    pthread_mutex_unlock(&g_conexion_lock);
}

// Con el candado puesto. NULL con el motivo en *r.
static KConexion* conexion(KValue* r) {
    if (g_conexion) return g_conexion;
    KCliError motivo;
    char err[256];
    g_conexion = kcliente_conectar(NULL, 2000, &motivo, err, sizeof err);
    if (!g_conexion) {
        char texto[512];
        if (motivo == KCLI_SIN_PERMISO || motivo == KCLI_ERROR)
            snprintf(texto, sizeof texto, "%s (%s)", kcliente_motivo_texto(motivo), err);
        else
            snprintf(texto, sizeof texto, "%s", kcliente_motivo_texto(motivo));
        *r = fallo(texto, true);
        return NULL;
    }
    static bool registrado = false;
    if (!registrado) {
        atexit(cerrar_conexion);
        registrado = true;
    }
    return g_conexion;
}

KFN_ARGS(admin_request) {
    Args* a = argsNew(2);
    argAdd(a, "line", ARG_STR, KV_NULL);
    argAdd(a, "options", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(admin_request) {
    return "Sends one order of the daemon protocol and gives its answer ({ok, ...}); without the daemon, "
           "{ok: false, error, unavailable: true}. Options: timeout (seconds)";
}
KFN_FUN(admin_request) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.request")) return KV_NULL;
    const char* linea = kfn_text(args, 0);
    if (!linea || !*linea || strchr(linea, '\n')) {
        LOG_ERROR("admin.request: give one order on one line");
        return KV_NULL;
    }
    KValue opciones = kfn_arg(args, 1);
    int espera = KDEMONIO_ESPERA_AUT_MS;
    KValue t = dc_is_dict(opciones) ? dc_dict_get(opciones, "timeout") : KV_NULL;
    if (kv_is_number(t) && kv_to_number(t) > 0) espera = (int)(kv_to_number(t) * 1000);
    pthread_mutex_lock(&g_conexion_lock);
    KValue r = KV_NULL;
    KConexion* c = conexion(&r);
    if (c) {
        KCliError motivo;
        char err[512];
        r = kcliente_pedir(c, linea, espera, &motivo, err, sizeof err);
        if (kv_is_null(r)) {
            // La conexión ya no sirve (el demonio se paró o tardó demasiado).
            kcliente_cerrar(g_conexion);
            g_conexion = NULL;
            bool sin = motivo == KCLI_NO_HAY || motivo == KCLI_TIEMPO;
            r = fallo(motivo == KCLI_NO_HAY ? kcliente_motivo_texto(motivo) : err, sin);
        }
    }
    pthread_mutex_unlock(&g_conexion_lock);
    return r;
}

// ============================================================================
// Registro en vivo
// ============================================================================

static const char* color(const char* codigo) {
    const char* no = getenv("NO_COLOR");
    if ((no && *no) || !isatty(STDOUT_FILENO)) return "";
    return codigo;
}

static void linea_registro(const char* linea) {
    const char* c = "";
    if (strstr(linea, "[ERROR]")) c = color("\x1b[31m");
    else if (strstr(linea, "[WARN]")) c = color("\x1b[33m");
    printf("%s%s%s\n", c, linea, *c ? color("\x1b[0m") : "");
}

static void lineas_de(KValue m) {
    KValue lineas = dc_dict_get(m, "lines");
    for (uint32_t i = 0; dc_is_array(lineas) && i < dc_array_len(lineas); i++) {
        KValue l = dc_array_get(lineas, i);
        if (dc_is_string(l)) linea_registro(dc_string_chars(l));
    }
    fflush(stdout);
}

KFN_ARGS(admin_follow) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, dc_string_new("daemon"));
    return a;
}
KFN_DESC(admin_follow) {
    return "Prints the logs of a script (or of the daemon) as they are written, until Ctrl+C or until the "
           "daemon closes; {ok, error} if it could not start";
}
KFN_FUN(admin_follow) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.follow")) return KV_NULL;
    const char* nombre = kfn_text(args, 0);
    if (!nombre) nombre = "daemon";
    char linea[KNOMBRE_MAX + 16];
    snprintf(linea, sizeof linea, "follow %s", nombre);
    // Su propia conexión: queda ocupada hasta el final.
    KCliError motivo;
    char err[512];
    KConexion* c = kcliente_conectar(NULL, 2000, &motivo, err, sizeof err);
    if (!c) return fallo(kcliente_motivo_texto(motivo), true);
    KValue r = kcliente_pedir(c, linea, KDEMONIO_ESPERA_AUT_MS, &motivo, err, sizeof err);
    if (kv_is_null(r)) {
        kcliente_cerrar(c);
        return fallo(err, motivo == KCLI_NO_HAY || motivo == KCLI_TIEMPO);
    }
    if (!kv_is_true(dc_dict_get(r, "ok"))) {   // la respuesta de error del demonio
        kcliente_cerrar(c);
        return r;
    }
    lineas_de(r);
    dc_release(r);
    for (;;) {
        char* l = kcliente_linea(c, -1, &motivo);
        if (!l) break;
        KValue m = desde_json(l);
        free(l);
        if (!kv_is_null(m)) lineas_de(m);
        dc_release(m);
    }
    kcliente_cerrar(c);
    KValue ok = dc_tree_new();
    dc_dict_put(ok, "ok", KV_TRUE);
    return ok;
}

// ============================================================================
// Agente de polkit
// ============================================================================

KFN_ARGS(admin_agent) {
    Args* a = argsNew(1);
    argAdd(a, "on", ARG_ANY, KV_TRUE);
    return a;
}
KFN_DESC(admin_agent) {
    return "admin.agent(true) starts pkttyagent so polkit asks for the password in this terminal; "
           "admin.agent(false) stops it";
}
KFN_FUN(admin_agent) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.agent")) return KV_NULL;
    KValue on = kfn_arg(args, 0);
    if (kv_is_null(on) || kv_is_true(on)) kagente_iniciar();
    else kagente_parar();
    return KV_NULL;
}

// ============================================================================
// El ayudante con root (kintsugi-installer)
// ============================================================================

static const char* ayudante(void) {
    const char* env = getenv("KINTSUGI_INSTALLER");
    return env && *env ? env : KINTSUGI_PREFIJO "/lib/kintsugi/kintsugi-installer";
}

// Lanza el ayudante (con pkexec si no somos root ni estamos en pruebas, salvo sin con_root).
// paquete: lo que se escribe en su entrada (puede ser NULL). Si salida no es
// NULL recoge lo que imprime (malloc; hasta 64 KiB).
static int lanzar(const char* const* args, bool con_root, const char* paquete, size_t paquete_len, char** salida) {
    size_t n_args = 0;
    while (args[n_args]) n_args++;
    const char** argv = calloc(n_args + 8, sizeof *argv);
    if (!argv) return -1;
    int n = 0;
    const char* datos = kdemonio_datos_prueba();
    bool directo = !con_root || datos || geteuid() == 0;
    if (!directo) argv[n++] = "pkexec";
    argv[n++] = ayudante();
    if (datos) {
        argv[n++] = "--data";
        argv[n++] = datos;
    }
    for (size_t i = 0; i < n_args; i++) argv[n++] = args[i];
    argv[n] = NULL;

    int p[2], s[2] = { -1, -1 };
    if (salida) *salida = NULL;
    if (pipe2(p, O_CLOEXEC) != 0) {
        free(argv);
        return -1;
    }
    if (salida && pipe2(s, O_CLOEXEC) != 0) {
        close(p[0]);
        close(p[1]);
        free(argv);
        return -1;
    }
    fflush(stdout);
    pid_t hijo = fork();
    if (hijo < 0) {
        free(argv);
        return -1;
    }
    if (hijo == 0) {
        dup2(p[0], STDIN_FILENO);
        if (salida) {
            dup2(s[1], STDOUT_FILENO);
        } else {
            // Su salida normal no hace falta (el resultado se muestra aquí);
            // los errores sí (stderr).
            int nulo = open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (nulo >= 0) dup2(nulo, STDOUT_FILENO);
        }
        execvp(argv[0], (char* const*)argv);
        fprintf(stderr, "Could not run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    free(argv);
    close(p[0]);
    // Que un ayudante que no lee no nos mate con SIGPIPE.
    struct sigaction ignorar = { .sa_handler = SIG_IGN }, antes;
    sigemptyset(&ignorar.sa_mask);
    sigaction(SIGPIPE, &ignorar, &antes);
    size_t enviado = 0;
    while (paquete && enviado < paquete_len) {
        ssize_t w = write(p[1], paquete + enviado, paquete_len - enviado);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        enviado += (size_t)w;
    }
    close(p[1]);
    sigaction(SIGPIPE, &antes, NULL);
    if (salida) {
        close(s[1]);
        size_t cap = 64 * 1024, len = 0;
        char* buf = malloc(cap + 1);
        for (;;) {
            ssize_t r = buf && len < cap ? read(s[0], buf + len, cap - len) : -1;
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            len += (size_t)r;
        }
        close(s[0]);
        if (buf) buf[len] = '\0';
        *salida = buf;
    }
    int estado;
    while (waitpid(hijo, &estado, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(estado)) return -1;
    return WEXITSTATUS(estado);
}

// El paquete de install: el .pz y su .kbc tal cual (el ayudante los guarda).
static char* paquete_de(const char* pz, const char* kbc, size_t* len, char* err, size_t err_size) {
    size_t pz_len, kbc_len;
    char* texto = kleer_archivo(pz, 16u * 1024 * 1024, &pz_len, err, err_size);
    if (!texto) return NULL;
    char* bc = kleer_archivo(kbc, 64u * 1024 * 1024, &kbc_len, err, err_size);
    if (!bc) {
        free(texto);
        return NULL;
    }
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "KINTSUGI-PACKAGE 1\npz %zu\n", pz_len);
    json_buf_put(&b, texto, pz_len);
    json_buf_printf(&b, "\nkbc %zu\n", kbc_len);
    json_buf_put(&b, bc, kbc_len);
    json_buf_puts(&b, "\n");
    free(texto);
    free(bc);
    *len = b.len;
    return json_buf_take(&b);
}

KFN_ARGS(admin_installer) {
    Args* a = argsNew(2);
    argAdd(a, "args", ARG_ANY, KV_NULL);
    argAdd(a, "options", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(admin_installer) {
    return "Runs kintsugi-installer (with pkexec unless root or KINTSUGI_DATA) with these arguments; "
           "options: pz and kbc (files of a package for install), input: text it reads (a password: the arguments can be seen by anyone), output: true to keep what it prints, "
           "root: false to run it as you (gateway-status). "
           "Gives {code, output, test}";
}
KFN_FUN(admin_installer) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.installer")) return KV_NULL;
    KValue lista = kfn_arg(args, 0);
    KValue opciones = kfn_arg(args, 1);
    if (!dc_is_array(lista) || dc_array_len(lista) == 0) {
        LOG_ERROR("admin.installer: give the arguments as an array of strings");
        return KV_NULL;
    }
    uint32_t n = dc_array_len(lista);
    const char** argv = calloc(n + 1, sizeof *argv);
    if (!argv) return KV_NULL;
    for (uint32_t i = 0; i < n; i++) {
        KValue v = dc_array_get(lista, i);
        if (!dc_is_string(v)) {
            LOG_ERROR("admin.installer: argument %u is not a string", i + 1);
            free(argv);
            return KV_NULL;
        }
        argv[i] = dc_string_chars(v);
    }
    char* paquete = NULL;
    size_t paquete_len = 0;
    KValue pz = dc_is_dict(opciones) ? dc_dict_get(opciones, "pz") : KV_NULL;
    KValue kbc = dc_is_dict(opciones) ? dc_dict_get(opciones, "kbc") : KV_NULL;
    if (dc_is_string(pz) && dc_is_string(kbc)) {
        char err[256];
        paquete = paquete_de(dc_string_chars(pz), dc_string_chars(kbc), &paquete_len, err, sizeof err);
        if (!paquete) {
            free(argv);
            LOG_ERROR("admin.installer: %s", err);
            return KV_NULL;
        }
    }
    KValue entrada = dc_is_dict(opciones) ? dc_dict_get(opciones, "input") : KV_NULL;
    if (!paquete && dc_is_string(entrada)) {
        paquete = strdup(dc_string_chars(entrada));
        paquete_len = paquete ? strlen(paquete) : 0;
    }
    bool con_salida = dc_is_dict(opciones) && kv_is_true(dc_dict_get(opciones, "output"));
    bool con_root = !dc_is_dict(opciones) || !kv_is_false(dc_dict_get(opciones, "root"));
    char* salida = NULL;
    int codigo = lanzar(argv, con_root, paquete, paquete_len, con_salida ? &salida : NULL);
    free(argv);
    if (paquete) explicit_bzero(paquete, paquete_len);   // puede ser una contraseña
    free(paquete);
    KValue r = dc_tree_new();
    dc_dict_put(r, "code", kv_int(codigo));
    dc_dict_put(r, "test", kv_bool(kdemonio_datos_prueba() != NULL || geteuid() == 0));
    if (salida) {
        kfn_put(r, "output", dc_string_new(salida));
        explicit_bzero(salida, strlen(salida));   // puede ser un token remoto
        free(salida);
    }
    return r;
}

// ============================================================================
// Tokens, permisos y nombres
// ============================================================================

static const char* dir_datos(void) {
    const char* datos = kdemonio_datos_prueba();
    return datos ? datos : KINTSUGI_DIR_DATOS;
}

static KValue permiso_obj(const char* permiso, const char* alcance) {
    KValue p = dc_tree_new();
    kfn_put(p, "permission", dc_string_new(permiso ? permiso : ""));
    kfn_put(p, "scope", dc_string_new(alcance ? alcance : ""));
    return p;
}

KFN_ARGS(admin_installed_permissions) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_installed_permissions) {
    return "Permissions in the token of an installed script: [{permission, scope}]; null if it is not "
           "installed (only to show them: the daemon is the one that checks them)";
}
KFN_FUN(admin_installed_permissions) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.installed_permissions")) return KV_NULL;
    const char* nombre = kfn_text(args, 0);
    if (!nombre || !knombre_valido(nombre)) return KV_NULL;
    char ruta[PATH_MAX];
    snprintf(ruta, sizeof ruta, "%s/scripts/%s.token", dir_datos(), nombre);
    size_t len;
    char* texto = kleer_archivo(ruta, 64 * 1024, &len, NULL, 0);
    if (!texto) return KV_NULL;
    KValue lista = dc_array_new(4);
    char* nl = strchr(texto, '\n');
    KValue obj;
    if (nl && json_parse(texto, (size_t)(nl - texto), &obj, NULL, 0)) {
        KValue ps = dc_dict_get(obj, "permissions");
        for (uint32_t i = 0; dc_is_array(ps) && i < dc_array_len(ps); i++) {
            KValue p = dc_array_get(ps, i);
            const char* pe = json_get_string(p, "permission");
            if (!pe) continue;
            KValue o = permiso_obj(pe, json_get_string(p, "scope"));
            dc_array_push(lista, o);
            dc_release(o);
        }
        dc_release(obj);
    }
    free(texto);
    return lista;
}

KFN_ARGS(admin_permission) {
    Args* a = argsNew(2);
    argAdd(a, "permission", ARG_STR, KV_NULL);
    argAdd(a, "scope", ARG_STR, dc_string_new(""));
    argAdd(a, "remote", ARG_BOOL, KV_FALSE);
    return a;
}
KFN_DESC(admin_permission) {
    return "Checks a permission and its scope: {ok, error, permission, description}. "
           "With remote true, for another computer (admin too, and not memory.*)";
}
KFN_FUN(admin_permission) {
    (void)ctx; (void)self;
    const char* permiso = kfn_text(args, 0);
    const char* alcance = kfn_text(args, 1);
    if (!alcance) alcance = "";
    KValue r = dc_tree_new();
    char err[256] = "";
    bool remoto = kv_is_true(kfn_arg(args, 2));
    bool ok = permiso && (remoto ? kpermiso_valido_remoto : kpermiso_valido)(permiso, alcance, err, sizeof err);
    dc_dict_put(r, "ok", kv_bool(ok));
    if (!ok) {
        kfn_put(r, "error", dc_string_new(permiso ? err : "give a permission"));
        return r;
    }
    kfn_put(r, "permission", dc_string_new(permiso));
    kfn_put(r, "description", dc_string_new(kpermiso_descripcion(permiso)));
    return r;
}

KFN_DESC(admin_pair_code) {
    return "A random code to pair another computer (pair-open of the daemon): XXXX-XXXX-XXXX-XXXX, 80 bits; "
           "null if the system gives no random numbers";
}
KFN_FUN(admin_pair_code) {
    (void)self; (void)args;
    if (!kfn_outside_daemon(ctx, "admin.pair_code")) return KV_NULL;
    unsigned char azar[16];
    if (getrandom(azar, sizeof azar, 0) != sizeof azar) return KV_NULL;
    char codigo[20];
    size_t n = 0;
    for (size_t i = 0; i < sizeof azar; i++) {
        if (i && i % 4 == 0) codigo[n++] = '-';
        codigo[n++] = KCODIGO_LETRAS[azar[i] & 31];   // 32 letras: todas igual de probables
    }
    codigo[n] = '\0';
    KValue r = dc_string_new(codigo);
    explicit_bzero(azar, sizeof azar);
    explicit_bzero(codigo, sizeof codigo);
    return r;
}

KFN_ARGS(admin_valid_name) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_valid_name) {
    return "true if it can be the name of an installed script (lowercase letters, digits, '_' and '-')";
}
KFN_FUN(admin_valid_name) {
    (void)ctx; (void)self;
    const char* n = kfn_text(args, 0);
    return kv_bool(n && knombre_valido(n));
}

KFN_ARGS(admin_reserved_name) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_reserved_name) { return "true if the name is reserved (the daemon uses it)"; }
KFN_FUN(admin_reserved_name) {
    (void)ctx; (void)self;
    const char* n = kfn_text(args, 0);
    return kv_bool(n && knombre_reservado(n));
}

KFN_ARGS(admin_file_hash) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_file_hash) { return "SHA-256 of a file in hexadecimal, or null if it cannot be read (absolute path)"; }
KFN_FUN(admin_file_hash) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.file_hash")) return KV_NULL;
    const char* ruta = kfn_text(args, 0);
    KValue datos = dc_buffer_new(4096);
    KValue r = KV_NULL;
    if (ruta && dc_buffer_read_file(datos, ruta)) {
        char hex[65];
        const DcBuffer* b = dc_buffer_ptr(datos);
        ksha256_hex(b->buffer, b->head, hex);
        r = dc_string_new(hex);
    }
    dc_release(datos);
    return r;
}

KFN_ARGS(admin_directives) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_directives) {
    return "What the daemon reads in a .pz: {app, module, unknown (the first directive it does not know, or \"\")}; "
           "null if the file cannot be read (absolute path)";
}
KFN_FUN(admin_directives) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.directives")) return KV_NULL;
    const char* ruta = kfn_text(args, 0);
    KDirectives d;
    if (!ruta || !kdemonio_leer_directivas(ruta, &d)) return KV_NULL;
    KValue r = dc_tree_new();
    dc_dict_put(r, "app", kv_bool(d.app));
    dc_dict_put(r, "module", kv_bool(d.module));
    KValue v = dc_string_new(d.unknown);
    dc_dict_put(r, "unknown", v);
    dc_release(v);
    return r;
}

// El mismo kintsugictl que ejecuta esto (KINTSUGI_CLI manda, como en vm.run).
static const char* este_kintsugictl(char* out, size_t size) {
    const char* programa = getenv("KINTSUGI_CLI");
    if (programa && *programa) return programa;
    ssize_t l = readlink("/proc/self/exe", out, size - 1);
    if (l <= 0) return "kintsugictl";
    out[l] = '\0';
    return out;
}

KFN_DESC(admin_paths) {
    return "Folders of the daemon's data: {data, scripts, remote, plugins, program, test, root} (plugins: the installed ones; program: this kintsugictl; "
           "test: KINTSUGI_DATA, without root or pkexec)";
}
KFN_FUN(admin_paths) {
    (void)ctx; (void)self; (void)args;
    KValue r = dc_tree_new();
    char ruta[PATH_MAX];
    kfn_put(r, "data", dc_string_new(dir_datos()));
    snprintf(ruta, sizeof ruta, "%s/scripts", dir_datos());
    kfn_put(r, "scripts", dc_string_new(ruta));
    snprintf(ruta, sizeof ruta, "%s/remote", dir_datos());
    kfn_put(r, "remote", dc_string_new(ruta));
    if (kdemonio_datos_prueba()) snprintf(ruta, sizeof ruta, "%s/plugins", dir_datos());
    else snprintf(ruta, sizeof ruta, "%s", PLUGINS_DIR);
    kfn_put(r, "plugins", dc_string_new(ruta));
    char propio[PATH_MAX];
    kfn_put(r, "program", dc_string_new(este_kintsugictl(propio, sizeof propio)));
    dc_dict_put(r, "test", kv_bool(kdemonio_datos_prueba() != NULL));
    dc_dict_put(r, "root", kv_bool(geteuid() == 0));
    return r;
}

// ============================================================================
// Tokens remotos
// ============================================================================

// access.json; si no se puede leer, vacío y lo dice (el demonio tampoco deja entrar a nadie).
static bool abrir_acceso(KAcceso* a) {
    char ruta[PATH_MAX], err[256] = "";
    snprintf(ruta, sizeof ruta, "%s/access.json", dir_datos());
    if (kacceso_abrir(ruta, a, err, sizeof err)) return true;
    LOG_ERROR("%s: %s", ruta, err);
    return false;
}

static KValue permisos_lista(const KPermiso* p, size_t n) {
    KValue lista = dc_array_new(n ? n : 1);
    for (size_t i = 0; i < n; i++) {
        KValue uno = permiso_obj(p[i].permiso, p[i].alcance);
        dc_array_push(lista, uno);
        dc_release(uno);
    }
    return lista;
}

static int por_nombre(const void* a, const void* b) {
    return strcmp(((const KTokenRemoto*)a)->nombre, ((const KTokenRemoto*)b)->nombre);
}

KFN_DESC(admin_remote_tokens) {
    return "The computers with a remote token: [{name, permissions (all it can do), own (its list), groups, enabled, "
           "expires, serial, created, by}] sorted by name";
}
KFN_FUN(admin_remote_tokens) {
    (void)self; (void)args;
    if (!kfn_outside_daemon(ctx, "admin.remote_tokens")) return KV_NULL;
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s/remote", dir_datos());
    KTokenRemoto* lista = NULL;
    size_t n = 0;
    KAcceso acceso;
    abrir_acceso(&acceso);
    DIR* d = opendir(dir);
    for (struct dirent* e; d && (e = readdir(d));) {
        size_t largo = strlen(e->d_name);
        if (largo < 6 || strcmp(e->d_name + largo - 5, ".json") != 0) continue;
        char ruta[PATH_MAX + 300];
        snprintf(ruta, sizeof ruta, "%s/%s", dir, e->d_name);
        size_t len;
        char* texto = kleer_archivo(ruta, KTOKEN_REMOTO_TEXTO_MAX, &len, NULL, 0);
        KTokenRemoto t;
        if (texto && ktoken_remoto_cuerpo_leer(texto, len, &t, NULL, 0)) {
            KTokenRemoto* mas = realloc(lista, (n + 1) * sizeof *lista);
            if (mas) {
                lista = mas;
                lista[n++] = t;
            }
        }
        free(texto);
    }
    if (d) closedir(d);
    if (n) qsort(lista, n, sizeof *lista, por_nombre);
    KValue r = dc_array_new(n ? n : 1);
    for (size_t i = 0; i < n; i++) {
        KValue t = dc_tree_new();
        kfn_put(t, "name", dc_string_new(lista[i].nombre));
        // Quien no está en access.json tiene lo firmado en su token.
        const KPersona* persona = kacceso_persona(&acceso, lista[i].nombre);
        KPermiso todos[KPERMISOS_MAX];
        size_t n_todos = 0;
        if (persona) kacceso_permisos(&acceso, persona, todos, &n_todos);
        kfn_put(t, "permissions", persona ? permisos_lista(todos, n_todos)
                                          : permisos_lista(lista[i].permisos, lista[i].n_permisos));
        kfn_put(t, "own", persona ? permisos_lista(persona->permisos.lista, persona->permisos.n)
                                  : permisos_lista(lista[i].permisos, lista[i].n_permisos));
        KValue grupos = dc_array_new(4);
        for (size_t j = 0; persona && j < persona->n_grupos; j++) {
            KValue g = dc_string_new(persona->grupos[j]);
            dc_array_push(grupos, g);
            dc_release(g);
        }
        kfn_put(t, "groups", grupos);
        dc_dict_put(t, "enabled", kv_bool(!persona || persona->activa));
        dc_dict_put(t, "expires", kv_int(lista[i].caduca));
        dc_dict_put(t, "serial", kv_int(lista[i].serie));
        kfn_put(t, "created", dc_string_new(lista[i].creado));
        kfn_put(t, "by", dc_string_new(lista[i].por));
        dc_array_push(r, t);
        dc_release(t);
    }
    free(lista);
    kacceso_liberar(&acceso);
    return r;
}

KFN_DESC(admin_access) {
    return "The groups of access.json and its serial, which the installer asks for: {serial, remote_admin, remote_users, terminal, groups: [{name, permissions}], shares}, "
           "or null if it cannot be read. shares: the shared folders, [{folder, write, hidden}]";
}
KFN_FUN(admin_access) {
    (void)self; (void)args;
    if (!kfn_outside_daemon(ctx, "admin.access")) return KV_NULL;
    KAcceso a;
    if (!abrir_acceso(&a)) return KV_NULL;
    KValue r = dc_tree_new(), grupos = dc_array_new(a.n_grupos ? a.n_grupos : 1);
    for (size_t i = 0; i < a.n_grupos; i++) {
        KValue g = dc_tree_new();
        kfn_put(g, "name", dc_string_new(a.grupos[i].nombre));
        kfn_put(g, "permissions", permisos_lista(a.grupos[i].permisos.lista, a.grupos[i].permisos.n));
        dc_array_push(grupos, g);
        dc_release(g);
    }
    dc_dict_put(r, "serial", kv_int(a.serie));
    dc_dict_put(r, "remote_admin", kv_bool(a.admin_remoto));
    dc_dict_put(r, "remote_users", kv_bool(a.usuarios_remotos));
    kfn_put(r, "terminal", dc_string_new(a.terminal));   // "": apagadas
    char equipo[KACCESO_EQUIPO_MAX];
    kacceso_equipo(&a, equipo);
    kfn_put(r, "name", dc_string_new(equipo));
    dc_dict_put(r, "name_chosen", kv_bool(a.equipo[0] != '\0'));   // si no, es el de host
    kfn_put(r, "groups", grupos);
    KValue carpetas = dc_array_new(a.n_carpetas ? a.n_carpetas : 1);
    for (size_t i = 0; i < a.n_carpetas; i++) {
        KValue c = dc_tree_new();
        kfn_put(c, "folder", dc_string_new(a.carpetas[i].carpeta));
        dc_dict_put(c, "write", kv_bool(a.carpetas[i].escribir));
        dc_dict_put(c, "hidden", kv_bool(a.carpetas[i].ocultos));
        dc_array_push(carpetas, c);
        dc_release(c);
    }
    kfn_put(r, "shares", carpetas);
    kacceso_liberar(&a);
    return r;
}

KFN_DESC(admin_users) {
    return "The Linux users of this computer (people, not the ones of the system): [{name, full_name, admin, ordinary, locked}], or null if "
           "access.json cannot be read. ordinary: its groups give nothing special. locked: turned off from Kintsugi";
}
KFN_FUN(admin_users) {
    (void)self; (void)args;
    if (!kfn_outside_daemon(ctx, "admin.users")) return KV_NULL;
    KAcceso a;
    if (!abrir_acceso(&a)) return KV_NULL;
    KRutas rutas;
    krutas_sistema(&rutas);
    const char* datos = kdemonio_datos_prueba();
    KCuenta* todas = !datos || krutas_datos(&rutas, datos) ? calloc(KCUENTAS_MAX, sizeof *todas) : NULL;
    size_t n = todas ? kcuentas_leer(&rutas, &a, todas, KCUENTAS_MAX) : 0;
    KValue r = dc_array_new(n ? (uint32_t)n : 1);
    for (size_t i = 0; i < n; i++) {
        KValue c = dc_tree_new();
        kfn_put(c, "name", dc_string_new(todas[i].nombre));
        kfn_put(c, "full_name", dc_string_new(todas[i].completo));
        dc_dict_put(c, "admin", kv_bool(todas[i].administra));
        dc_dict_put(c, "ordinary", kv_bool(todas[i].corriente));
        dc_dict_put(c, "locked", kv_bool(todas[i].apagada));
        dc_array_push(r, c);
        dc_release(c);
    }
    free(todas);
    kacceso_liberar(&a);
    return r;
}

KFN_ARGS(admin_remote_check) {
    Args* a = argsNew(3);
    argAdd(a, "url", ARG_STR, KV_NULL);
    argAdd(a, "token", ARG_STR, KV_NULL);
    argAdd(a, "ca", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(admin_remote_check) {
    return "Connects to a kintsugi-gateway with a remote token and sends one order: {ok, error, answer "
           "(what the daemon said about the token: remote, permissions, expires), certificate_expires}. ca: the only certificate to trust (a .pem)";
}
KFN_FUN(admin_remote_check) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.remote_check")) return KV_NULL;
    const char* url = kfn_text(args, 0);
    const char* token = kfn_text(args, 1);
    char err[512];
    const char* ca = kfn_text(args, 2);
    KRemotoGuardado g = { 0 };
    if (kremoto_es_nombre(url)) {
        if (!kremoto_guardado_leer(url, &g, err, sizeof err)) return fallo(err, false);
        url = g.url;
        token = g.token;
        ca = g.ca;
    }
    char* respuesta = NULL;
    KRemoto* c = NULL;
    if (!url) snprintf(err, sizeof err, "give the URL");
    else if (!kremoto_url_valida(url, err, sizeof err)) c = NULL;
    else if (!token || !*token) snprintf(err, sizeof err, "no remote token");
    else c = kremoto_conectar(url, token, ca, 15000, &respuesta, err, sizeof err);
    kremoto_guardado_soltar(&g);
    KValue r;
    if (!c) {
        r = fallo(err, false);
    } else {
        // Una orden de verdad: que el demonio responde por esa conexión.
        char* hola = kremoto_pedir(c, "hello", 10000, err, sizeof err);
        long long caduca = kremoto_certificado_caduca(c);
        kremoto_cerrar(c);
        if (!hola) {
            r = fallo(err, false);
        } else {
            free(hola);
            r = dc_tree_new();
            dc_dict_put(r, "ok", KV_TRUE);
            if (caduca) dc_dict_put(r, "certificate_expires", kv_int(caduca));
        }
    }
    if (respuesta) {
        KValue v = desde_json(respuesta);
        if (!kv_is_null(v)) {
            dc_dict_put(r, "answer", v);
            dc_release(v);
        }
        free(respuesta);
    }
    return r;
}

// ============================================================================
// Abrir una app instalada: el proceso pasa a ser `kintsugictl --app NOMBRE -- ARGS`
// ============================================================================

KFN_ARGS(admin_run_app) {
    Args* a = argsNew(4);
    argAdd(a, "name", ARG_STR, KV_NULL);
    argAdd(a, "args", ARG_ANY, KV_NULL);
    argAdd(a, "folder", ARG_ANY, KV_NULL);
    argAdd(a, "route", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(admin_run_app) {
    return "Opens an installed app (!# app) in this terminal: this program becomes `kintsugictl --app NAME -- ARGS` "
           "(it does not come back; false if it could not). folder: where its relative paths start (its !# files). route: where it opens";
}
KFN_FUN(admin_run_app) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.run_app")) return KV_FALSE;
    const char* nombre = kfn_text(args, 0);
    KValue resto = kfn_arg(args, 1);
    if (!nombre || !knombre_valido(nombre)) {
        LOG_ERROR("admin.run_app: \"%s\" is not a valid name", nombre ? nombre : "");
        return KV_FALSE;
    }
    uint32_t n = dc_is_array(resto) ? dc_array_len(resto) : 0;
    char** argv = calloc(n + 6, sizeof *argv);
    if (!argv) return KV_FALSE;
    char propio[PATH_MAX];
    const char* programa = este_kintsugictl(propio, sizeof propio);
    int a = 0;
    argv[a++] = (char*)programa;
    argv[a++] = "--app";
    argv[a++] = (char*)nombre;
    argv[a++] = "--";
    for (uint32_t i = 0; i < n; i++) {
        KValue v = dc_array_get(resto, i);
        if (dc_is_string(v)) argv[a++] = (char*)dc_string_chars(v);
    }
    argv[a] = NULL;
    // Siempre se fija: otra app pudo abrir esta y dejar la suya.
    KValue carpeta = kfn_arg(args, 2);
    if (dc_is_string(carpeta)) setenv("KINTSUGI_APP_DIR", dc_string_chars(carpeta), 1);
    else unsetenv("KINTSUGI_APP_DIR");
    KValue ruta = kfn_arg(args, 3);
    if (dc_is_string(ruta)) setenv("KINTSUGI_ROUTE", dc_string_chars(ruta), 1);
    fflush(stdout);
    fflush(stderr);
    cerrar_conexion();
    kagente_parar();
    execvp(programa, argv);
    LOG_ERROR("admin.run_app: cannot run %s: %s", programa, strerror(errno));
    free(argv);
    return KV_FALSE;
}
