// Plugin `daemon`: el estado global del demonio desde los scripts.
//
//   !# permission state.read "sensores.*"
//   !# permission state.write "casa.luces"
//
//   var t = daemon.read("sensores.temp");
//   daemon.write("casa.luces", "apagadas");
//   var nuevo = daemon.wait("sensores.temp", 30);   // hasta que cambie (o null)
//
//
// Un script instalado corre dentro del demonio y usa sus funciones directas
// (con los permisos de su token). Uno sin instalar habla por el socket con
// la sesión que abrió kintsugictl al pedir sus permisos.
//
// Demonio de otra máquina (por su kintsugi-gateway, con un token remoto de
// kintsugictl remote add en esa máquina):
//
//   daemon.connect("wss://casa:7443/", "TOKEN");   // o solo la dirección y
//                                                  // KINTSUGI_REMOTE_TOKEN
// o, sin tocar el script, KINTSUGI_REMOTE=wss://casa:7443/ y
// KINTSUGI_REMOTE_TOKEN=... al ejecutarlo, o KINTSUGI_REMOTE=NOMBRE con una
// guardada por kintsugictl remote connect. Desde ahí read, write, delete,
// wait, modules y los módulos de !# connect van a ese demonio, con los
// permisos del token. daemon.close() vuelve al de esta máquina.

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "kintsugi_plugin_api.h"
#include "logging.h"
#include "VMInstruction.h"
#include "utils/json.h"
#include "utils/num_cast.h"
#include "demonio/demonio.h"
#include "demonio/cliente.h"
#include "waiter.h"
#include "guardados.h"
#include "remoto.h"
#include <time.h>

KFN_PLUGIN_NAME("daemon");
KFN_PLUGIN_VERSION("1.0.0");
KFN_PLUGIN_DESC("Shared global state of the Kintsugi daemon (with permissions)");

#define ESPERA_MAX_S 300

static KValue desde_json(const char* json) {
    KValue v;
    if (!json || !json_parse(json, strlen(json), &v, NULL, 0)) return KV_NULL;
    return v;
}

static char* a_json(KValue v) {
    JsonBuf b;
    json_buf_init(&b);
    json_write(&b, v);
    return json_buf_take(&b);
}

static const char* clave_arg(KValue args, const char* funcion) {
    KValue clave = dc_is_array(args) && dc_array_len(args) > 0 ? dc_array_get(args, 0) : args;
    if (!dc_is_string(clave)) {
        LOG_ERROR("daemon.%s: the first argument must be the key (a string)", funcion);
        return NULL;
    }
    return dc_string_chars(clave);
}

static void avisar(struct VM* vm, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static const char* texto_arg(KValue args, uint32_t i, const char* que, const char* cual);
static bool palabra_valida(const char* s);

// Sin demonio el script sigue: se avisa una sola vez y cada llamada da null.
static atomic_bool g_sin_demonio_avisado = false;

// ----------------------------------------------------------------------------
// Demonio remoto: una conexión compartida (con candado) con la pasarela de
// la otra máquina. Se abre en la primera llamada y se vuelve a abrir si se
// cerró o lleva mucho sin usarse (la pasarela cierra a los 10 min).
// ----------------------------------------------------------------------------

#define REMOTO_PLAZO_MS     15000
#define REMOTO_RECONECTAR_S 300    // sin usar más que esto: conexión nueva
#define REMOTO_REINTENTO_S  5      // tras no poder conectar, no se insiste antes

static pthread_mutex_t g_remoto_mx = PTHREAD_MUTEX_INITIALIZER;
static KRemoto* g_remoto = NULL;
static char*    g_remoto_url = NULL;       // con dirección: los daemon.* van ahí
static char*    g_remoto_token = NULL;
static char*    g_remoto_ca = NULL;        // el certificado de una guardada (NULL: KINTSUGI_REMOTE_CA)
static char*    g_remoto_info = NULL;      // la respuesta a remote (JSON)
static time_t   g_remoto_uso = 0;          // último uso (reloj monotónico, s)
static time_t   g_remoto_fallo = 0;        // último intento fallido
static char     g_remoto_motivo[512];      // y por qué
static bool     g_remoto_no_vale = false;  // KINTSUGI_REMOTE no se pudo leer (g_remoto_motivo)
static bool     g_remoto_env = false;      // ya se miró KINTSUGI_REMOTE
static bool     g_remoto_avisado = false;  // avisado de que no se puede conectar

static time_t segundos_ahora(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

static char* copia(const char* s) { return s ? strdup(s) : NULL; }

// ¿Van los daemon.* a un demonio remoto? La primera vez mira KINTSUGI_REMOTE.
static bool remoto_elegido(struct VM* vm) {
    if (kdemonio_es_script(vm)) return false;
    pthread_mutex_lock(&g_remoto_mx);
    if (!g_remoto_env) {
        g_remoto_env = true;
        const char* url = getenv("KINTSUGI_REMOTE");
        const char* token = getenv("KINTSUGI_REMOTE_TOKEN");
        if (kremoto_es_nombre(url)) {
            // Si no se puede leer, los daemon.* dan null: nunca van al de esta máquina.
            KRemotoGuardado g;
            g_remoto_no_vale = !kremoto_guardado_leer(url, &g, g_remoto_motivo, sizeof g_remoto_motivo);
            g_remoto_url = g_remoto_no_vale ? copia(url) : g.url;
            g_remoto_token = g.token;
            g_remoto_ca = g.ca;
        } else if (url && *url) {
            g_remoto_url = copia(url);
            g_remoto_token = copia(token && *token ? token : "");
        }
    }
    bool si = g_remoto_url != NULL;
    pthread_mutex_unlock(&g_remoto_mx);
    return si;
}

static void remoto_olvidar(void) {
    kremoto_cerrar(g_remoto);
    g_remoto = NULL;
}

// Con el candado tomado: que haya conexión abierta. false con err si no.
static bool remoto_asegurar(char* err, size_t es) {
    time_t ahora = segundos_ahora();
    if (g_remoto && (!kremoto_abierta(g_remoto) || ahora - g_remoto_uso > REMOTO_RECONECTAR_S)) remoto_olvidar();
    if (g_remoto) return true;
    if (g_remoto_no_vale) {
        snprintf(err, es, "%s", g_remoto_motivo);
        return false;
    }
    if (g_remoto_fallo && ahora - g_remoto_fallo < REMOTO_REINTENTO_S) {
        snprintf(err, es, "%s", g_remoto_motivo);
        return false;
    }
    if (!g_remoto_token || !*g_remoto_token) {
        snprintf(err, es, "no remote token: daemon.connect(url, token) or KINTSUGI_REMOTE_TOKEN "
                          "(kintsugictl remote add on the other machine)");
        return false;
    }
    char* info = NULL;
    g_remoto = kremoto_conectar(g_remoto_url, g_remoto_token, g_remoto_ca, REMOTO_PLAZO_MS, &info, err, es);
    if (!g_remoto) {
        free(info);
        g_remoto_fallo = ahora;
        snprintf(g_remoto_motivo, sizeof g_remoto_motivo, "%s", err);
        return false;
    }
    free(g_remoto_info);
    g_remoto_info = info;
    g_remoto_fallo = 0;
    g_remoto_uso = ahora;
    g_remoto_avisado = false;
    LOG_INFO("daemon: connected to the remote daemon at %s", g_remoto_url);
    return true;
}

// Una orden al demonio remoto. Devuelve la respuesta (ok o no) o KV_NULL con
// err (no se pudo conectar o la conexión falló).
static KValue remoto_respuesta(const char* linea, int timeout_ms, char* err, size_t es) {
    pthread_mutex_lock(&g_remoto_mx);
    char* texto = NULL;
    if (remoto_asegurar(err, es)) {
        texto = kremoto_pedir(g_remoto, linea, timeout_ms, err, es);
        g_remoto_uso = segundos_ahora();
        if (!texto) remoto_olvidar();
    }
    pthread_mutex_unlock(&g_remoto_mx);
    if (!texto) return KV_NULL;
    KValue r = desde_json(texto);
    free(texto);
    if (!dc_is_dict(r)) {
        dc_release(r);
        snprintf(err, es, "the remote daemon sent something that is not JSON");
        return KV_NULL;
    }
    return r;
}

// Avisa una vez por racha de fallos de que el demonio remoto no responde.
static void avisar_remoto(struct VM* vm, const char* funcion, const char* err) {
    pthread_mutex_lock(&g_remoto_mx);
    bool ya = g_remoto_avisado;
    g_remoto_avisado = true;
    pthread_mutex_unlock(&g_remoto_mx);
    if (ya) LOG_ERROR("daemon.%s: %s", funcion, err);
    else avisar(vm, "⚠️  daemon.%s: cannot use the remote daemon: %s; daemon calls give null", funcion, err);
}

static KValue por_remoto(struct VM* vm, const char* funcion, const char* linea, int timeout_ms) {
    char err[512];
    KValue r = remoto_respuesta(linea, timeout_ms, err, sizeof err);
    if (kv_is_null(r)) {
        avisar_remoto(vm, funcion, err);
        return KV_NULL;
    }
    if (!kv_is_true(dc_dict_get(r, "ok"))) {
        const char* e = json_get_string(r, "error");
        LOG_ERROR("daemon.%s: %s", funcion, e ? e : "daemon error");
        dc_release(r);
        return KV_NULL;
    }
    return r;
}

// Petición por el socket (script sin instalar) o al demonio remoto.
// Devuelve el objeto o KV_NULL.
static KValue por_socket(struct VM* vm, const char* funcion, const char* linea) {
    if (remoto_elegido(vm)) return por_remoto(vm, funcion, linea, REMOTO_PLAZO_MS);
    if (kcliente_sesion_fallida()) {
        if (!atomic_exchange(&g_sin_demonio_avisado, true)) {
            avisar(vm, "⚠️  daemon.%s: the daemon is not running; daemon calls give null "
                       "(start it with: sudo dinitctl start kintsugi)", funcion);
        }
        return KV_NULL;
    }
    char err[512];
    KValue r = kcliente_sesion_pedir(linea, 10000, err, sizeof err);
    if (kv_is_null(r)) {
        LOG_ERROR("daemon.%s: %s", funcion, err);
        return KV_NULL;
    }
    if (!kv_is_true(dc_dict_get(r, "ok"))) {
        const char* e = json_get_string(r, "error");
        LOG_ERROR("daemon.%s: %s", funcion, e ? e : "daemon error");
        dc_release(r);
        return KV_NULL;
    }
    return r;
}

// ----------------------------------------------------------------------------

KFN_DESC(daemon_read) { return "Read a key of the global state (null if it does not exist)"; }

KFN_FUN(daemon_read) {
    (void)self;
    const char* clave = clave_arg(args, "read");
    if (!clave) return KV_NULL;
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        char* json = NULL;
        char err[512];
        int r = kdemonio_local_leer(vm, clave, &json, NULL, err, sizeof err);
        if (r < 0) LOG_ERROR("daemon.read: %s", err);
        KValue v = r == 0 ? desde_json(json) : KV_NULL;
        free(json);
        return v;
    }
    char linea[256];
    snprintf(linea, sizeof linea, "read %s", clave);
    KValue r = por_socket(vm, "read", linea);
    if (kv_is_null(r)) return KV_NULL;
    KValue v = dc_dict_get(r, "value");
    dc_retain(v);
    dc_release(r);
    return v;
}

KFN_DESC(daemon_write) { return "Write a key of the global state; true if it worked"; }

KFN_FUN(daemon_write) {
    (void)self;
    const char* clave = clave_arg(args, "write");
    if (!clave) return KV_FALSE;
    char* json = a_json(kfn_arg(args, 1));
    struct VM* vm = kctx_vm(ctx);
    bool ok;
    if (kdemonio_es_script(vm)) {
        char err[512];
        ok = kdemonio_local_escribir(vm, clave, json, err, sizeof err) == 0;
        if (!ok) LOG_ERROR("daemon.write: %s", err);
    } else {
        size_t n = strlen(clave) + strlen(json) + 16;
        char* linea = malloc(n);
        snprintf(linea, n, "write %s %s", clave, json);
        KValue r = por_socket(vm, "write", linea);
        ok = !kv_is_null(r);
        dc_release(r);
        free(linea);
    }
    free(json);
    return kv_bool(ok);
}

KFN_DESC(daemon_delete) { return "Delete a key of the global state; true if it worked"; }

KFN_FUN(daemon_delete) {
    (void)self;
    const char* clave = clave_arg(args, "delete");
    if (!clave) return KV_FALSE;
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        char err[512];
        bool ok = kdemonio_local_borrar(vm, clave, err, sizeof err) == 0;
        if (!ok) LOG_ERROR("daemon.delete: %s", err);
        return kv_bool(ok);
    }
    char linea[256];
    snprintf(linea, sizeof linea, "delete %s", clave);
    KValue r = por_socket(vm, "delete", linea);
    bool ok = !kv_is_null(r);
    dc_release(r);
    return kv_bool(ok);
}

// daemon.wait dentro del demonio: una espera automática del servicio. El
// script recibe el valor (sin await) y, mientras, su VM no ocupa un worker.
// El servicio la revisa al cambiar el estado global (waiter_wake, wake_check)
// y al llegar el plazo.
typedef struct {
    uint64_t version;
    uint64_t plazo_ns;
    char     clave[];
} EsperaClave;

static bool espera_clave_check(void* p) {
    EsperaClave* e = p;
    return kdemonio_version_clave(e->clave) != e->version || waiter_now_ns() >= e->plazo_ns;
}

static KValue espera_clave_complete(void* p) {
    EsperaClave* e = p;
    if (kdemonio_version_clave(e->clave) == e->version) return KV_NULL;   // venció el plazo
    char* json = kdemonio_valor_clave(e->clave);
    KValue v = desde_json(json);
    free(json);
    return v;
}

static KValue espera_clave(struct VM* vm, const char* clave, uint64_t version, long segundos) {
    size_t n = strlen(clave) + 1;
    EsperaClave* e = malloc(sizeof *e + n);
    if (!e) return KV_NULL;
    e->version = version;
    e->plazo_ns = waiter_now_ns() + (uint64_t)segundos * 1000000000ull;
    memcpy(e->clave, clave, n);
    WaiterSpec spec = { .check = espera_clave_check, .complete = espera_clave_complete,
                        .cleanup = free, .ctx = e, .tag = "daemon.wait", .vm = vm,
                        .deadline_ns = e->plazo_ns, .wake_check = true, .auto_await = true };
    return waiter_start_spec(&spec);
}

KFN_DESC(daemon_wait) {
    return "Wait until a key changes (at most N seconds, 30 by default); returns the new value or null";
}

KFN_FUN(daemon_wait) {
    (void)self;
    const char* clave = clave_arg(args, "wait");
    if (!clave) return KV_NULL;
    KValue s = kfn_arg(args, 1);
    long segundos = kv_is_number(s) ? kv_num_to_long(kv_to_number(s)) : 30;
    if (segundos < 0) segundos = 0;
    if (segundos > ESPERA_MAX_S) segundos = ESPERA_MAX_S;
    struct VM* vm = kctx_vm(ctx);
    char err[512];

    if (kdemonio_es_script(vm)) {
        uint64_t version = 0;
        if (kdemonio_local_leer(vm, clave, NULL, &version, err, sizeof err) < 0) {
            LOG_ERROR("daemon.wait: %s", err);
            return KV_NULL;
        }
        return espera_clave(vm, clave, version, segundos);
    }

    // Sin instalar: la versión por la sesión y la espera por una conexión
    // propia (los permisos son del proceso, valen en las dos).
    char linea[256];
    snprintf(linea, sizeof linea, "read %s", clave);
    KValue r = por_socket(vm, "wait", linea);
    if (kv_is_null(r)) return KV_NULL;
    int64_t version = 0;
    json_get_int(r, "key_version", &version);
    dc_release(r);
    snprintf(linea, sizeof linea, "wait %s %lld %ld", clave, (long long)version, segundos);

    if (remoto_elegido(vm)) {
        // Otra conexión con el mismo token: la compartida sigue libre mientras.
        pthread_mutex_lock(&g_remoto_mx);
        char* url = copia(g_remoto_url);
        char* token = copia(g_remoto_token);
        char* ca = copia(g_remoto_ca);
        pthread_mutex_unlock(&g_remoto_mx);
        KRemoto* c = url && token ? kremoto_conectar(url, token, ca, REMOTO_PLAZO_MS, NULL, err, sizeof err) : NULL;
        if (!c && (!url || !token)) snprintf(err, sizeof err, "out of memory");
        free(url);
        free(token);
        free(ca);
        char* texto = c ? kremoto_pedir(c, linea, (int)(segundos + 5) * 1000, err, sizeof err) : NULL;
        kremoto_cerrar(c);
        if (!texto) {
            LOG_ERROR("daemon.wait: %s", err);
            return KV_NULL;
        }
        KValue resp = desde_json(texto);
        free(texto);
        KValue v = KV_NULL;
        if (!kv_is_true(dc_dict_get(resp, "ok"))) {
            const char* e = json_get_string(resp, "error");
            LOG_ERROR("daemon.wait: %s", e ? e : "daemon error");
        } else if (kv_is_true(dc_dict_get(resp, "changed"))) {
            v = dc_dict_get(resp, "value");
            dc_retain(v);
        }
        dc_release(resp);
        return v;
    }

    KCliError motivo;
    KConexion* c = kcliente_conectar(NULL, 2000, &motivo, err, sizeof err);
    if (!c) {
        LOG_ERROR("daemon.wait: %s", kcliente_motivo_texto(motivo));
        return KV_NULL;
    }
    KValue resp = kcliente_pedir(c, linea, (int)(segundos + 5) * 1000, &motivo, err, sizeof err);
    kcliente_cerrar(c);
    if (kv_is_null(resp)) {
        LOG_ERROR("daemon.wait: %s", err);
        return KV_NULL;
    }
    KValue v = KV_NULL;
    if (!kv_is_true(dc_dict_get(resp, "ok"))) {
        const char* e = json_get_string(resp, "error");
        LOG_ERROR("daemon.wait: %s", e ? e : "daemon error");
    } else if (kv_is_true(dc_dict_get(resp, "changed"))) {
        v = dc_dict_get(resp, "value");
        dc_retain(v);
    }
    dc_release(resp);
    return v;
}

KFN_DESC(daemon_scripts) { return "Status of the installed scripts (needs !# permission scripts.view)"; }

KFN_FUN(daemon_scripts) {
    (void)self; (void)args;
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        char err[512];
        char* json = kdemonio_local_scripts(vm, err, sizeof err);
        if (!json) {
            LOG_ERROR("daemon.scripts: %s", err);
            return KV_NULL;
        }
        KValue v = desde_json(json);
        free(json);
        return v;
    }
    KValue r = por_socket(vm, "scripts", "status");
    if (kv_is_null(r)) return KV_NULL;
    KValue v = dc_dict_get(r, "scripts");
    dc_retain(v);
    dc_release(r);
    return v;
}

// El campo `campo` de una respuesta del demonio, o null.
static KValue campo_de(KValue r, const char* campo) {
    if (kv_is_null(r)) return KV_NULL;
    KValue v = dc_dict_get(r, campo);
    dc_retain(v);
    dc_release(r);
    return v;
}

// Lo que dio el puente: su JSON, o null con el error en el registro.
static KValue del_puente(char* json, const char* funcion, const char* err) {
    if (!json) {
        LOG_ERROR("daemon.%s: %s", funcion, err);
        return KV_NULL;
    }
    KValue v = desde_json(json);
    free(json);
    return v;
}

KFN_DESC(daemon_logs) {
    return "The last lines a script wrote: daemon.logs(\"name\", 50); \"daemon\" is the daemon itself "
           "(needs !# permission scripts.view)";
}

KFN_FUN(daemon_logs) {
    (void)self;
    const char* nombre = texto_arg(args, 0, "logs", "first argument (script name)");
    if (!nombre) return KV_NULL;
    KValue l = kfn_arg(args, 1);
    long lineas = kv_is_number(l) ? kv_num_to_long(kv_to_number(l)) : 50;
    if (!palabra_valida(nombre) || lineas < 1) {
        LOG_ERROR("daemon.logs: usage: daemon.logs(name, lines)");
        return KV_NULL;
    }
    unsigned n = lineas > 200 ? 200 : (unsigned)lineas;
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        char err[512] = "";
        char* json = kdemonio_local_registro(vm, nombre, n, err, sizeof err);
        return del_puente(json, "logs", err);
    }
    char linea[160];
    snprintf(linea, sizeof linea, "logs %s %u", nombre, n);
    return campo_de(por_socket(vm, "logs", linea), "lines");
}

KFN_DESC(daemon_permissions) {
    return "The permissions of the installed scripts: [{name, token, permissions...}] (needs !# permission scripts.view)";
}

KFN_FUN(daemon_permissions) {
    (void)self; (void)args;
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        char err[512] = "";
        char* json = kdemonio_local_permisos(vm, err, sizeof err);
        return del_puente(json, "permissions", err);
    }
    return campo_de(por_socket(vm, "permissions", "permissions"), "installed");
}

static KValue controlar(struct VM* vm, KValue args, const char* orden) {
    const char* nombre = texto_arg(args, 0, orden, "first argument (script name)");
    if (!nombre) return KV_FALSE;
    if (!palabra_valida(nombre)) {
        LOG_ERROR("daemon.%s: invalid name", orden);
        return KV_FALSE;
    }
    if (kdemonio_es_script(vm)) {
        char err[512] = "";
        bool ok = kdemonio_local_controlar(vm, orden, nombre, err, sizeof err) == 0;
        if (!ok) LOG_ERROR("daemon.%s: %s", orden, err);
        return kv_bool(ok);
    }
    char linea[160];
    snprintf(linea, sizeof linea, "%s %s", orden, nombre);
    KValue r = por_socket(vm, orden, linea);
    bool ok = !kv_is_null(r);
    dc_release(r);
    return kv_bool(ok);
}

KFN_DESC(daemon_start) {
    return "Start an installed script; true if the daemon accepts it (needs !# permission scripts.control \"name\")";
}
KFN_FUN(daemon_start) { (void)self; return controlar(kctx_vm(ctx), args, "start"); }

KFN_DESC(daemon_stop) {
    return "Stop an installed script; true if the daemon accepts it (needs !# permission scripts.control \"name\")";
}
KFN_FUN(daemon_stop) { (void)self; return controlar(kctx_vm(ctx), args, "stop"); }

KFN_DESC(daemon_reload) {
    return "Load an installed script again; true if the daemon accepts it (needs !# permission scripts.control \"name\")";
}
KFN_FUN(daemon_reload) { (void)self; return controlar(kctx_vm(ctx), args, "reload"); }

KFN_DESC(daemon_caller) {
    return "Who made the call this module is answering: {name, kind} (kind: \"remote\", \"user\" or \"script\"; "
           "label, if there is one: how that computer calls itself, only to show it), "
           "or null outside a call";
}
KFN_FUN(daemon_caller) {
    (void)self; (void)args;
    char* json = kdemonio_local_quien(kctx_vm(ctx));
    KValue v = desde_json(json);
    free(json);
    return v;
}

KFN_DESC(daemon_allowed) {
    return "true if this script and who is calling it both have a permission: daemon.allowed(\"scripts.control\", \"home\") "
           "(only in installed scripts)";
}
KFN_FUN(daemon_allowed) {
    (void)self;
    const char* permiso = texto_arg(args, 0, "allowed", "first argument (permission)");
    if (!permiso) return KV_FALSE;
    KValue o = kfn_arg(args, 1);
    char err[512] = "";
    int r = kdemonio_local_permitido(kctx_vm(ctx), permiso, dc_is_string(o) ? dc_string_chars(o) : NULL, err, sizeof err);
    if (r < 0) LOG_ERROR("daemon.allowed: %s", err);
    return kv_bool(r > 0);
}

KFN_DESC(daemon_files) {
    return "Files of the shared folders (kintsugictl access share): daemon.files({op: \"list\", path: \"/home/ana/Documents\"}) "
           "-> {ok: true, value} or {ok: false, error}. op: folders, info, list, read, write, finish, discard, make_dir, "
           "move, copy, remove (only in installed scripts, with shares.read or shares.write, which whoever calls needs too)";
}
KFN_FUN(daemon_files) {
    (void)self;
    KValue encargo = kfn_arg(args, 0);
    if (!dc_is_dict(encargo)) {
        LOG_ERROR("daemon.files: the argument must be an object: {op: \"list\", path: \"/folder\"}");
        return KV_NULL;
    }
    char* linea = a_json(encargo);
    char err[512] = "out of memory";
    char* json = linea ? kdemonio_local_archivos(kctx_vm(ctx), linea, err, sizeof err) : NULL;
    free(linea);
    if (!json) LOG_ERROR("daemon.files: %s", err);
    KValue v = desde_json(json);
    free(json);
    return v;
}

KFN_DESC(daemon_system) {
    return "How the computer is: daemon.system(\"summary\") (memory, disks, load), \"processes\" or \"services\" "
           "(needs !# permission system.view)";
}
KFN_FUN(daemon_system) {
    (void)self;
    KValue v = kfn_arg(args, 0);
    const char* que = kv_is_null(v) ? "summary" : texto_arg(args, 0, "system", "first argument (summary, processes or services)");
    if (!que) return KV_NULL;
    if (!palabra_valida(que)) {
        LOG_ERROR("daemon.system: it gives \"summary\", \"processes\" or \"services\"");
        return KV_NULL;
    }
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        char err[512] = "";
        char* json = kdemonio_local_sistema(vm, que, err, sizeof err);
        return del_puente(json, "system", err);
    }
    char linea[96];
    snprintf(linea, sizeof linea, "system %s", que);
    return campo_de(por_socket(vm, "system", linea), "value");
}

KFN_DESC(daemon_screen) {
    return "An installed app on the screen of this computer, which has no desktop: daemon.screen(\"show\", \"board\") and "
           "daemon.screen(\"clear\", \"board\") -> {ok, error}; daemon.screen(\"status\", \"board\") -> {enabled, showing, busy, "
           "error} (only in installed scripts, with !# permission screen.show \"board\", which whoever calls needs too; "
           "kintsugictl access screen on)";
}
KFN_FUN(daemon_screen) {
    (void)self;
    const char* op = texto_arg(args, 0, "screen", "first argument (show, clear or status)");
    const char* app = op ? texto_arg(args, 1, "screen", "second argument (the name of an app)") : NULL;
    if (!app) return KV_NULL;
    if (strcmp(op, "show") != 0 && strcmp(op, "clear") != 0 && strcmp(op, "status") != 0) {
        LOG_ERROR("daemon.screen: the first argument must be \"show\", \"clear\" or \"status\"");
        return KV_NULL;
    }
    char err[512] = "";
    char* json = kdemonio_local_pantalla(kctx_vm(ctx), op, app, err, sizeof err);
    if (!json) LOG_ERROR("daemon.screen: %s", err);
    KValue v = desde_json(json);
    free(json);
    return v;
}

KFN_DESC(daemon_namespace) {
    return "Prefix of the script's own keys (written without asking): \"board\" or \"tmp.PID\"";
}

KFN_FUN(daemon_namespace) {
    (void)self; (void)args;
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        const char* f = vm && vm->file ? strrchr(vm->file, '/') : NULL;
        char nombre[80];
        snprintf(nombre, sizeof nombre, "%s", f ? f + 1 : "");
        char* punto = strrchr(nombre, '.');
        if (punto) *punto = '\0';
        return dc_string_new(nombre);
    }
    if (remoto_elegido(vm)) return KV_NULL;   // una conexión remota no tiene espacio propio
    char texto[32];
    snprintf(texto, sizeof texto, "tmp.%d", (int)getpid());
    return dc_string_new(texto);
}

KFN_DESC(daemon_connected) { return "true if the script can use the daemon (the remote one after daemon.connect)"; }

KFN_FUN(daemon_connected) {
    (void)self; (void)args;
    struct VM* vm = kctx_vm(ctx);
    if (remoto_elegido(vm)) {
        char err[512];
        pthread_mutex_lock(&g_remoto_mx);
        bool ok = remoto_asegurar(err, sizeof err);
        pthread_mutex_unlock(&g_remoto_mx);
        return kv_bool(ok);
    }
    return kv_bool(kdemonio_es_script(vm) || kcliente_sesion_activa());
}

KFN_DESC(daemon_connect) {
    return "Use the daemon of another machine through its kintsugi-gateway: daemon.connect(\"NAME\"), one that is "
           "already paired (daemon.remotes), or daemon.connect(\"wss://HOST:PORT/\", token) (the token from kintsugictl "
           "remote add there; without it, KINTSUGI_REMOTE_TOKEN); true if the daemon accepted it";
}

KFN_FUN(daemon_connect) {
    (void)self;
    struct VM* vm = kctx_vm(ctx);
    if (kdemonio_es_script(vm)) {
        LOG_ERROR("daemon.connect: not available in installed scripts");
        return KV_FALSE;
    }
    const char* url = texto_arg(args, 0, "connect", "first argument (a saved name or wss://HOST:PORT/)");
    if (!url) return KV_FALSE;
    KValue t = kfn_arg(args, 1);
    const char* token = dc_is_string(t) ? dc_string_chars(t) : getenv("KINTSUGI_REMOTE_TOKEN");
    if (!kv_is_null(t) && !dc_is_string(t)) {
        LOG_ERROR("daemon.connect: the second argument must be the remote token (a string)");
        return KV_FALSE;
    }
    char err[512];
    // Por su nombre: la clave la pone quien la guardó y el script no la ve.
    KRemotoGuardado g = { 0 };
    bool guardado = kremoto_es_nombre(url);
    if (guardado && !kv_is_null(t)) snprintf(err, sizeof err, "a saved connection (\"%.64s\") already has its token", url);
    else if (guardado && kremoto_guardado_leer(url, &g, err, sizeof err)) err[0] = '\0';
    else if (!guardado && kremoto_url_valida(url, err, sizeof err)) err[0] = '\0';
    if (err[0]) {
        LOG_ERROR("daemon.connect: %s", err);
        return KV_FALSE;
    }
    pthread_mutex_lock(&g_remoto_mx);
    remoto_olvidar();
    free(g_remoto_url);
    free(g_remoto_token);
    free(g_remoto_ca);
    free(g_remoto_info);
    g_remoto_ca = NULL;
    g_remoto_no_vale = false;
    // Aunque no se pueda conectar, los daemon.* siguen yendo a esta
    // dirección (y dan null): no se cambia sin avisar al demonio local.
    g_remoto_url = guardado ? g.url : copia(url);
    g_remoto_token = guardado ? g.token : copia(token ? token : "");
    g_remoto_ca = g.ca;
    g_remoto_info = NULL;
    g_remoto_env = true;
    g_remoto_fallo = 0;
    g_remoto_avisado = false;
    bool ok = g_remoto_url && g_remoto_token && remoto_asegurar(err, sizeof err);
    if (!g_remoto_url || !g_remoto_token) snprintf(err, sizeof err, "out of memory");
    pthread_mutex_unlock(&g_remoto_mx);
    if (!ok) LOG_ERROR("daemon.connect: %s", err);
    vm_state_changed(vm);
    return kv_bool(ok);
}

KFN_DESC(daemon_remotes) {
    return "The other computers this user is paired with (kintsugictl remote connect), for daemon.connect(name): "
           "[{name, url, expires, usable}] (usable: false if it expired or cannot be read). Never the token";
}

KFN_FUN(daemon_remotes) {
    (void)self; (void)args;
    if (kdemonio_es_script(kctx_vm(ctx))) {
        LOG_ERROR("daemon.remotes: not available in installed scripts");
        return KV_NULL;
    }
    size_t n = 0;
    char** nombres = kremoto_guardados(&n);
    KValue lista = dc_array_new(n ? n : 1);
    for (size_t i = 0; i < n; i++) {
        KRemotoGuardado g;
        char err[512];
        bool ok = kremoto_guardado_leer(nombres[i], &g, err, sizeof err);
        KValue r = dc_tree_new();
        kfn_put(r, "name", dc_string_new(nombres[i]));
        kfn_put(r, "url", dc_string_new(ok ? g.url : ""));
        dc_dict_put(r, "expires", ok && g.caduca ? kv_int(g.caduca) : KV_NULL);
        dc_dict_put(r, "usable", kv_bool(ok && (!g.caduca || g.caduca > (long long)time(NULL))));
        dc_array_push(lista, r);
        dc_release(r);
        kremoto_guardado_soltar(&g);
        free(nombres[i]);
    }
    free(nombres);
    return lista;
}

KFN_DESC(daemon_close) { return "Stop using the remote daemon (back to the daemon of this machine)"; }

KFN_FUN(daemon_close) {
    (void)self; (void)args;
    pthread_mutex_lock(&g_remoto_mx);
    remoto_olvidar();
    free(g_remoto_url);
    free(g_remoto_token);
    free(g_remoto_ca);
    free(g_remoto_info);
    g_remoto_url = g_remoto_token = g_remoto_ca = g_remoto_info = NULL;
    g_remoto_env = true;   // KINTSUGI_REMOTE tampoco
    pthread_mutex_unlock(&g_remoto_mx);
    vm_state_changed(kctx_vm(ctx));
    return KV_NULL;
}

KFN_ARGS(daemon_admin) {
    Args* a = argsNew(2);
    argAdd(a, "what", ARG_STR, KV_NULL);
    argAdd(a, "value", ARG_ANY, KV_NULL);
    return a;
}

KFN_DESC(daemon_admin) {
    return "Administer the computer of the remote connection (needs its permission admin): admin(\"access\"), admin(\"users\"), admin(\"people\"), "
           "admin(\"audit\", n) or admin(\"change\", [order, ...]). Gives {ok, ...} or {ok: false, code, error}";
}

KFN_FUN(daemon_admin) {
    (void)self;
    const char* que = texto_arg(args, 0, "admin", "first argument");
    if (!que) return KV_NULL;
    if (!palabra_valida(que) || !remoto_elegido(kctx_vm(ctx))) {
        LOG_ERROR("daemon.admin: only with a remote connection (daemon.connect or KINTSUGI_REMOTE)");
        return KV_NULL;
    }
    KValue valor = kfn_arg(args, 1);
    char* json = kv_is_null(valor) ? NULL : a_json(valor);
    size_t n = strlen(que) + (json ? strlen(json) : 0) + 16;
    char* linea = malloc(n);
    char err[512] = "out of memory";
    KValue r = KV_NULL;
    if (linea) {
        snprintf(linea, n, "admin %s %s", que, json ? json : "");
        r = remoto_respuesta(linea, 30000, err, sizeof err);   // un cambio puede tardar 20 s
    }
    free(linea);
    free(json);
    if (!kv_is_null(r)) return r;
    r = dc_tree_new();
    dc_dict_put(r, "ok", kv_bool(false));
    kfn_put(r, "error", dc_string_new(err));
    return r;
}

KFN_DESC(daemon_info) {
    return "The remote connection: {url, name, expires, permissions} (null if not connected to a remote daemon)";
}

KFN_FUN(daemon_info) {
    (void)self; (void)args;
    if (!remoto_elegido(kctx_vm(ctx))) return KV_NULL;
    pthread_mutex_lock(&g_remoto_mx);
    char err[512];
    bool ok = remoto_asegurar(err, sizeof err);
    char* info = ok ? copia(g_remoto_info) : NULL;
    char* url = copia(g_remoto_url);
    pthread_mutex_unlock(&g_remoto_mx);
    KValue r = desde_json(info);
    free(info);
    KValue out = KV_NULL;
    if (dc_is_dict(r)) {
        out = dc_tree_new();
        kfn_put(out, "url", dc_string_new(url ? url : ""));
        dc_dict_put(out, "name", dc_dict_get(r, "remote"));
        dc_dict_put(out, "expires", dc_dict_get(r, "expires"));
        dc_dict_put(out, "permissions", dc_dict_get(r, "permissions"));
    }
    free(url);
    dc_release(r);
    return out;
}

// ----------------------------------------------------------------------------
// Módulos: con  !# connect "store" in store  se escribe store.tasks y
// store.add(x); el compilador lo convierte en daemon._get / daemon._call.
//
// Los datos de un módulo solo se leen; para cambiarlos se llama a una de sus
// funciones. Si el módulo no está cargado se avisa una vez y todo da null.
// ----------------------------------------------------------------------------

#include <pthread.h>
#include <stdarg.h>
#include "vm_output.h"

#define AVISADOS_MAX 64
static pthread_mutex_t g_avisados_mx = PTHREAD_MUTEX_INITIALIZER;
static char g_avisados[AVISADOS_MAX][64];
static size_t g_n_avisados = 0;

// Avisa una sola vez por módulo de que no está cargado.
static void avisar(struct VM* vm, const char* fmt, ...) {
    char texto[700];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(texto, sizeof texto - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n > sizeof texto - 2) n = (int)sizeof texto - 2;
    texto[n++] = '\n';
    texto[n] = '\0';
    vm_write(vm, texto, (size_t)n);
}

static void avisar_no_cargado(struct VM* vm, const char* modulo, const char* motivo) {
    pthread_mutex_lock(&g_avisados_mx);
    for (size_t i = 0; i < g_n_avisados; i++) {
        if (strcmp(g_avisados[i], modulo) == 0) {
            pthread_mutex_unlock(&g_avisados_mx);
            return;
        }
    }
    if (g_n_avisados < AVISADOS_MAX) snprintf(g_avisados[g_n_avisados++], sizeof g_avisados[0], "%s", modulo);
    pthread_mutex_unlock(&g_avisados_mx);
    avisar(vm, "⚠️  The module \"%s\" was not loaded (%s); every access to it gives null", modulo, motivo);
}

static bool no_cargado(const char* codigo) {
    return !strcmp(codigo, "not_found") || !strcmp(codigo, "not_running") || !strcmp(codigo, "not_module");
}

// ----------------------------------------------------------------------------
// Llamadas que no paran la ventana (docs/implementation/estres-procesos.md)
// ----------------------------------------------------------------------------
// Dentro de un evento de una ventana (una tarea: vm_call_task), _get y _call
// devuelven una espera automática: la petición sale por una conexión propia y
// el servicio de esperas lee la respuesta; mientras tanto la ventana sigue.
// Las conexiones se reutilizan (no se abre una por llamada ni se salta el
// tope de peticiones del demonio).

#define GRUPO_MAX 4
#define ASYNC_PLAZO_MS 15000

static pthread_mutex_t g_grupo_mx = PTHREAD_MUTEX_INITIALIZER;
static KConexion* g_grupo[GRUPO_MAX];
static int g_grupo_n = 0;

static KConexion* grupo_tomar(void) {
    pthread_mutex_lock(&g_grupo_mx);
    KConexion* c = g_grupo_n > 0 ? g_grupo[--g_grupo_n] : NULL;
    pthread_mutex_unlock(&g_grupo_mx);
    if (c) return c;
    KCliError motivo;
    char err[256];
    return kcliente_conectar(NULL, 2000, &motivo, err, sizeof err);
}

static void grupo_devolver(KConexion* c) {
    pthread_mutex_lock(&g_grupo_mx);
    if (g_grupo_n < GRUPO_MAX) {
        g_grupo[g_grupo_n++] = c;
        c = NULL;
    }
    pthread_mutex_unlock(&g_grupo_mx);
    kcliente_cerrar(c);
}

typedef struct {
    KConexion* c;
    uint64_t   plazo_ns;
    char*      respuesta;     // la línea JSON, cuando llega
    bool       cerrada;       // el demonio cerró o falló la conexión
    char       que[160];      // "modulo.nombre" para los mensajes
} ModuloAsync;

// Lee lo que haya sin esperar. true cuando hay respuesta o ya no la habrá.
static bool modulo_async_check(void* p) {
    ModuloAsync* a = p;
    KConexion* c = a->c;
    for (;;) {
        char* nl = c->len ? memchr(c->buf, '\n', c->len) : NULL;
        if (nl) {
            size_t n = (size_t)(nl - c->buf);
            a->respuesta = malloc(n + 1);
            if (!a->respuesta) { a->cerrada = true; return true; }
            memcpy(a->respuesta, c->buf, n);
            a->respuesta[n] = '\0';
            memmove(c->buf, nl + 1, c->len - n - 1);
            c->len -= n + 1;
            return true;
        }
        if (c->len >= KLINEA_MAX) { a->cerrada = true; return true; }
        if (c->cap - c->len < 4096) {
            size_t cap = c->cap ? c->cap * 2 : 8192;
            char* buf = realloc(c->buf, cap);
            if (!buf) { a->cerrada = true; return true; }
            c->buf = buf;
            c->cap = cap;
        }
        ssize_t n = recv(c->fd, c->buf + c->len, c->cap - c->len, MSG_DONTWAIT);
        if (n > 0) { c->len += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return waiter_now_ns() >= a->plazo_ns;
        a->cerrada = true;   // 0: cerró; otro error: igual
        return true;
    }
}

static KValue modulo_async_complete(void* p) {
    ModuloAsync* a = p;
    if (!a->respuesta) {
        LOG_ERROR("%s: %s", a->que, a->cerrada ? "the daemon closed the connection" : "the daemon did not answer in time");
        return KV_NULL;
    }
    KValue r = desde_json(a->respuesta);
    KValue v = KV_NULL;
    if (!kv_is_true(dc_dict_get(r, "ok"))) {
        const char* e = json_get_string(r, "error");
        LOG_ERROR("%s: %s", a->que, e ? e : "daemon error");
    } else {
        v = dc_dict_get(r, "value");
        dc_retain(v);
    }
    dc_release(r);
    return v;
}

static void modulo_async_cleanup(void* p) {
    ModuloAsync* a = p;
    // Solo vuelve al grupo si su respuesta se leyó entera (si no, la que
    // falta llegaría a la siguiente llamada).
    if (a->c && a->respuesta && !a->cerrada && a->c->len == 0) grupo_devolver(a->c);
    else kcliente_cerrar(a->c);
    free(a->respuesta);
    free(a);
}

// ¿Puede la VM pararse aquí? Solo en una tarea (un evento de una ventana) o en el
// scheduler; en el resto (el programa principal, onframe) se espera en el sitio
// y la llamada síncrona es más rápida.
static bool puede_pararse(struct VM* vm) {
    return vm && (vm->task_base != VM_NO_DEPTH || vm->can_suspend);
}

// La petición como espera automática; KV_NULL si no se pudo mandar (entonces
// se hace síncrona).
static KValue modulo_async(struct VM* vm, const char* linea, const char* modulo, const char* nombre) {
    KConexion* c = grupo_tomar();
    if (!c) return KV_NULL;
    if (!kcliente_enviar(c, linea)) {
        kcliente_cerrar(c);
        return KV_NULL;
    }
    ModuloAsync* a = calloc(1, sizeof *a);
    if (!a) {
        kcliente_cerrar(c);
        return KV_NULL;
    }
    a->c = c;
    a->plazo_ns = waiter_now_ns() + (uint64_t)ASYNC_PLAZO_MS * 1000000ull;
    snprintf(a->que, sizeof a->que, "%s.%s", modulo, nombre);
    WaiterSpec spec = { .check = modulo_async_check, .complete = modulo_async_complete,
                        .cleanup = modulo_async_cleanup, .ctx = a, .tag = "module", .vm = vm,
                        .deadline_ns = a->plazo_ns, .has_fd = true, .fd = c->fd, .auto_await = true };
    return waiter_start_spec(&spec);
}

// Lee una variable (funcion == NULL) o llama a una función del módulo.
static KValue usar_modulo_ok(struct VM* vm, const char* modulo, const char* nombre, bool llamar,
                             const char* args_json, bool* ok);

static KValue usar_modulo(struct VM* vm, const char* modulo, const char* nombre, bool llamar,
                          const char* args_json) {
    bool ok;
    return usar_modulo_ok(vm, modulo, nombre, llamar, args_json, &ok);
}

// Como usar_modulo; *ok dice si el demonio respondió sin error (una función
// que devuelve null también es ok).
static KValue usar_modulo_ok(struct VM* vm, const char* modulo, const char* nombre, bool llamar,
                             const char* args_json, bool* ok) {
    *ok = false;
    if (kdemonio_es_script(vm)) {
        char* json = NULL;
        char codigo[24], err[512];
        int r = kdemonio_local_modulo(vm, modulo, llamar ? NULL : nombre, llamar ? nombre : NULL, args_json, &json,
                                      codigo, sizeof codigo, err, sizeof err);
        if (r != 0) {
            if (no_cargado(codigo)) avisar_no_cargado(vm, modulo, err);
            else LOG_ERROR("%s.%s: %s", modulo, nombre, err);
            return KV_NULL;
        }
        KValue v = desde_json(json);
        free(json);
        *ok = true;
        return v;
    }
    bool remoto = remoto_elegido(vm);
    if (!remoto && !kcliente_sesion_activa()) {
        avisar_no_cargado(vm, modulo, kcliente_sesion_fallida() ? "the daemon is not running"
                                                                : "missing !# permission modules.use");
        return KV_NULL;
    }
    size_t n = strlen(modulo) + strlen(nombre) + (args_json ? strlen(args_json) : 0) + 32;
    char* linea = malloc(n);
    if (!linea) return KV_NULL;
    if (llamar) snprintf(linea, n, "module_call %s %s %s", modulo, nombre, args_json ? args_json : "[]");
    else snprintf(linea, n, "module_get %s %s", modulo, nombre);
    if (!remoto && puede_pararse(vm)) {
        KValue w = modulo_async(vm, linea, modulo, nombre);
        if (!kv_is_null(w)) {
            free(linea);
            *ok = true;   // la vista se rehace al tomar el resultado (vm_await_take_result)
            return w;
        }
    }
    char err[512];
    KValue r = remoto ? remoto_respuesta(linea, 15000, err, sizeof err)
                      : kcliente_sesion_pedir(linea, 15000, err, sizeof err);
    free(linea);
    if (kv_is_null(r)) {
        avisar_no_cargado(vm, modulo, err);
        return KV_NULL;
    }
    if (!kv_is_true(dc_dict_get(r, "ok"))) {
        const char* codigo = json_get_string(r, "code");
        const char* e = json_get_string(r, "error");
        if (codigo && no_cargado(codigo)) avisar_no_cargado(vm, modulo, e ? e : codigo);
        else LOG_ERROR("%s.%s: %s", modulo, nombre, e ? e : "daemon error");
        dc_release(r);
        return KV_NULL;
    }
    KValue v = dc_dict_get(r, "value");
    dc_retain(v);
    dc_release(r);
    *ok = true;
    return v;
}

static const char* texto_arg(KValue args, uint32_t i, const char* que, const char* cual) {
    KValue v = kfn_arg(args, i);
    if (!dc_is_string(v)) {
        LOG_ERROR("daemon.%s: the %s must be a string", que, cual);
        return NULL;
    }
    return dc_string_chars(v);
}

// _get y _call no se escriben a mano: los genera !# connect al compilar
// (modulo.variable y modulo.funcion(...)). Ver Interpreter/src/modules/connect.c.
KFN_DESC(daemon__get) {
    return "Internal (!# connect): read an exported variable of a daemon module";
}

KFN_FUN(daemon__get) {
    (void)self;
    const char* modulo = texto_arg(args, 0, "module_get", "first argument (module)");
    const char* nombre = modulo ? texto_arg(args, 1, "module_get", "second argument (variable)") : NULL;
    if (!nombre) return KV_NULL;
    return usar_modulo(kctx_vm(ctx), modulo, nombre, false, NULL);
}

KFN_DESC(daemon__call) {
    return "Internal (!# connect): call an exported function of a daemon module";
}

KFN_FUN(daemon__call) {
    (void)self;
    const char* modulo = texto_arg(args, 0, "module_call", "first argument (module)");
    const char* nombre = modulo ? texto_arg(args, 1, "module_call", "second argument (function)") : NULL;
    if (!nombre) return KV_NULL;
    uint32_t n = dc_is_array(args) ? dc_array_len(args) : 0;
    KValue resto = dc_array_new(n > 2 ? n - 2 : 0);
    for (uint32_t i = 2; i < n; i++) dc_array_push(resto, dc_array_get(args, i));
    char* json = a_json(resto);
    dc_release(resto);
    struct VM* vm = kctx_vm(ctx);
    bool ok = false;
    KValue v = usar_modulo_ok(vm, modulo, nombre, true, json, &ok);
    free(json);
    // La función pudo cambiar los datos del módulo: la vista los vuelve a leer.
    if (ok) vm_state_changed(vm);
    return v;
}

// ----------------------------------------------------------------------------
// Listar los módulos (no pide permisos: solo nombres, estado y exportados)
// ----------------------------------------------------------------------------

// Pide "modules" por la sesión o, si el script no tiene (no declara
// permisos), por una conexión de un momento. KV_NULL sin demonio.
static KValue modulos_por_socket(struct VM* vm) {
    char err[512];
    KValue r = KV_NULL;
    if (remoto_elegido(vm)) {
        r = por_remoto(vm, "modules", "modules", 5000);
        return r;
    }
    if (kcliente_sesion_activa()) {
        r = kcliente_sesion_pedir("modules", 5000, err, sizeof err);
    } else {
        KCliError motivo;
        KConexion* c = kcliente_conectar(NULL, 1000, &motivo, err, sizeof err);
        if (c) {
            r = kcliente_pedir(c, "modules", 5000, &motivo, err, sizeof err);
            kcliente_cerrar(c);
        }
    }
    if (kv_is_null(r) || !kv_is_true(dc_dict_get(r, "ok"))) {
        if (!atomic_exchange(&g_sin_demonio_avisado, true)) {
            avisar(vm, "⚠️  daemon.modules: the daemon is not running; there are no modules "
                       "(start it with: sudo dinitctl start kintsugi)");
        }
        dc_release(r);
        return KV_NULL;
    }
    return r;
}

static KValue lista_modulos(struct VM* vm) {
    KValue r;
    if (kdemonio_es_script(vm)) {
        char err[512];
        char* json = kdemonio_local_modulos(vm, err, sizeof err);
        if (!json) {
            LOG_ERROR("daemon.modules: %s", err);
            return KV_NULL;
        }
        r = desde_json(json);
        free(json);
    } else {
        r = modulos_por_socket(vm);
    }
    if (kv_is_null(r)) return KV_NULL;
    KValue lista = dc_dict_get(r, "modules");
    dc_retain(lista);
    dc_release(r);
    return lista;
}

KFN_DESC(daemon_modules) {
    return "Daemon modules: [{name, state, exports, calls}] (empty without the daemon)";
}

KFN_FUN(daemon_modules) {
    (void)self; (void)args;
    KValue lista = lista_modulos(kctx_vm(ctx));
    return kv_is_null(lista) ? dc_array_new(0) : lista;
}

KFN_ARGS(daemon_module_exists) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}

KFN_DESC(daemon_module_exists) {
    return "true if the daemon has that module installed (its state says if it is serving)";
}

KFN_FUN(daemon_module_exists) {
    (void)self;
    const char* nombre = texto_arg(args, 0, "module_exists", "argument (module name)");
    if (!nombre) return KV_FALSE;
    KValue lista = lista_modulos(kctx_vm(ctx));
    bool existe = false;
    for (uint32_t i = 0; dc_is_array(lista) && i < dc_array_len(lista) && !existe; i++) {
        const char* n = json_get_string(dc_array_get(lista, i), "name");
        existe = n && strcmp(n, nombre) == 0;
    }
    dc_release(lista);
    return kv_bool(existe);
}

// ----------------------------------------------------------------------------
// Memoria de las VMs del demonio (docs/implementation/memoria-y-depurador.md):
// root y las variables globales de los scripts. Necesita
//   !# permission memory.read "NOMBRE"   (o "*")  y  memory.write  para cambiar,
// que se conceden con la contraseña de administrador.
// ----------------------------------------------------------------------------

// Sin espacios ni saltos: va en una línea del protocolo.
static bool palabra_valida(const char* s) {
    if (!s || !*s || strlen(s) > 63) return false;
    for (const char* p = s; *p; p++)
        if ((unsigned char)*p <= ' ') return false;
    return true;
}

static bool memoria_dentro(struct VM* vm, const char* funcion) {
    if (!kdemonio_es_script(vm)) return false;
    LOG_ERROR("daemon.%s: not available in installed scripts (use it from a script run with kintsugictl)", funcion);
    return true;
}

KFN_DESC(daemon_memory) {
    return "Memory of the daemon's VMs: daemon.memory() = {root, scripts}; daemon.memory(\"name\") = its global "
           "variables {var: {type, value}}; daemon.memory(\"name\", \"var\") = {type, value} "
           "(needs !# permission memory.read)";
}

KFN_FUN(daemon_memory) {
    (void)self;
    struct VM* vm = kctx_vm(ctx);
    if (memoria_dentro(vm, "memory")) return KV_NULL;
    KValue a0 = kfn_arg(args, 0), a1 = kfn_arg(args, 1);
    if (kv_is_null(a0)) {
        KValue r = por_socket(vm, "memory", "memory");
        if (kv_is_null(r)) return KV_NULL;
        KValue out = dc_tree_new();
        dc_dict_put(out, "root", dc_dict_get(r, "root"));
        dc_dict_put(out, "scripts", dc_dict_get(r, "scripts"));
        dc_release(r);
        return out;
    }
    const char* nombre = texto_arg(args, 0, "memory", "first argument (script name)");
    const char* variable = kv_is_null(a1) ? NULL : texto_arg(args, 1, "memory", "second argument (variable)");
    if (!nombre || (!kv_is_null(a1) && !variable)) return KV_NULL;
    if (!palabra_valida(nombre) || (variable && !palabra_valida(variable))) {
        LOG_ERROR("daemon.memory: invalid name");
        return KV_NULL;
    }
    char linea[160];
    snprintf(linea, sizeof linea, "memory_get %s%s%s", nombre, variable ? " " : "", variable ? variable : "");
    KValue r = por_socket(vm, "memory", linea);
    if (kv_is_null(r)) return KV_NULL;
    KValue v = dc_dict_get(r, "value");
    dc_retain(v);
    dc_release(r);
    return v;
}

KFN_DESC(daemon_memory_set) {
    return "Change a global variable of a running daemon script: daemon.memory_set(\"name\", \"var\", value); "
           "true if it worked (needs !# permission memory.write)";
}

KFN_FUN(daemon_memory_set) {
    (void)self;
    struct VM* vm = kctx_vm(ctx);
    if (memoria_dentro(vm, "memory_set")) return KV_FALSE;
    const char* nombre = texto_arg(args, 0, "memory_set", "first argument (script name)");
    const char* variable = nombre ? texto_arg(args, 1, "memory_set", "second argument (variable)") : NULL;
    if (!variable) return KV_FALSE;
    if (!palabra_valida(nombre) || !palabra_valida(variable)) {
        LOG_ERROR("daemon.memory_set: invalid name");
        return KV_FALSE;
    }
    char* json = a_json(kfn_arg(args, 2));
    if (!json) return KV_FALSE;
    size_t n = strlen(nombre) + strlen(variable) + strlen(json) + 32;
    char* linea = malloc(n);
    KValue r = KV_NULL;
    if (linea) {
        snprintf(linea, n, "memory_set %s %s %s", nombre, variable, json);
        r = por_socket(vm, "memory_set", linea);
    }
    free(linea);
    free(json);
    bool ok = !kv_is_null(r);
    dc_release(r);
    return kv_bool(ok);
}
