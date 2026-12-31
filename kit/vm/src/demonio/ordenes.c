// Las órdenes del protocolo: qué hace cada una. Aquí ya se puede ejecutar: los
// permisos los mira protocolo.c con su tabla.
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/sistema.h"
#include "demonio/cliente.h"
#include "demonio/estado_global.h"
#include "logging.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ESPERA_MAX_S 300

void korden_hello(KConexionD* c, const KPeticion* p) {
    (void)p;
    char extra[96];
    snprintf(extra, sizeof extra, ",\"daemon\":\"kintsugi\",\"pid\":%d", (int)getpid());
    kresponder_ok(c, extra);
}

// ============================================================================
// Scripts y registros
// ============================================================================

void korden_status(KConexionD* c, const KPeticion* p) {
    (void)p;
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_printf(&b, ",\"pid\":%d,\"uptime_s\":%lld,\"keys\":%zu,\"scripts\":", (int)getpid(),
                    (long long)(time(NULL) - D.arranque), keg_cuenta());
    kscripts_estado_json(&b);
    json_buf_puts(&b, ",\"connections\":");
    kprocesos_json(&b);
    krespuesta_enviar(c, &b);
}

void korden_system(KConexionD* c, const KPeticion* p) {
    const char* que = p->argv[1] ? p->argv[1] : "summary";
    if (!ksistema_vale(que)) {
        kresponder_error(c, "usage", "usage: system summary|processes|services");
        return;
    }
    char err[256] = "it could not be read";
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"value\":");
    if (ksistema_json(que, "", &b, err, sizeof err)) {
        krespuesta_enviar(c, &b);
        return;
    }
    json_buf_free(&b);
    kresponder_error(c, "system", "%s", err);
}

// Con D.lock puesto.
static KRegistro* registro_de(const char* nombre) {
    if (strcmp(nombre, "daemon") == 0) return &D.registro;
    KScript* s = kscript_buscar(nombre);
    return s ? &s->registro : NULL;
}

// Las últimas n líneas; si `seguir`, también las que lleguen después.
static void responder_registro(KConexionD* c, const char* nombre, size_t n, bool seguir) {
    if (!nombre) nombre = "daemon";
    JsonBuf b;
    krespuesta_abrir(&b);
    pthread_mutex_lock(&D.lock);
    KRegistro* r = registro_de(nombre);
    if (r) {
        json_buf_puts(&b, ",\"name\":");
        json_put_string(&b, nombre);
        json_buf_puts(&b, ",\"lines\":");
        kregistro_json(r, n, &b);
        if (seguir) {
            c->siguiendo = true;
            c->seguir_total = r->total;
            snprintf(c->seguir, sizeof c->seguir, "%s", nombre);
        }
    }
    pthread_mutex_unlock(&D.lock);
    if (r) {
        krespuesta_enviar(c, &b);
        return;
    }
    json_buf_free(&b);
    kresponder_error(c, "not_found", "there is no installed script called \"%s\"", nombre);
}

void korden_logs(KConexionD* c, const KPeticion* p) {
    size_t n = p->argv[2] ? (size_t)strtoul(p->argv[2], NULL, 10) : 50;
    responder_registro(c, p->argv[1], n == 0 || n > KREG_LINEAS ? KREG_LINEAS : n, false);
}

void korden_follow(KConexionD* c, const KPeticion* p) {
    responder_registro(c, p->argv[1], 20, true);
}

void korden_follow_seguir(KConexionD* c) {
    if (!c->siguiendo) return;
    JsonBuf b;
    json_buf_init(&b);
    pthread_mutex_lock(&D.lock);
    KRegistro* r = registro_de(c->seguir);
    bool hay = r && r->total > c->seguir_total;
    if (!r) c->siguiendo = false;
    if (hay) {
        krespuesta_abrir(&b);
        json_buf_puts(&b, ",\"lines\":");
        c->seguir_total = kregistro_nuevas(r, c->seguir_total, &b);
    }
    pthread_mutex_unlock(&D.lock);
    if (hay) krespuesta_enviar(c, &b);
}

void korden_permissions(KConexionD* c, const KPeticion* p) {
    (void)p;
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"installed\":");
    kscripts_permisos_json(&b);
    json_buf_puts(&b, ",\"temporary\":");
    kprocesos_json(&b);
    krespuesta_enviar(c, &b);
}

// El nombre, antes de preguntar o apuntar nada: puede ser cualquier texto. Sin él, lo dice cada orden.
bool korden_script_revisar(KConexionD* c, const KPeticion* p, KPregunta* q) {
    (void)q;
    if (!p->argv[1] || knombre_valido(p->argv[1])) return true;
    kresponder_error(c, "usage", "invalid script name");
    return false;
}

void korden_control(KConexionD* c, const KPeticion* p) {
    const char *orden = p->argv[0], *nombre = p->argv[1];
    if (!nombre) {
        kresponder_error(c, "usage", "usage: %s NAME", orden);
        return;
    }
    char err[256];
    const char* fallo = strcmp(orden, "stop") == 0 ? kscript_detener(nombre, err, sizeof err)
                                                   : kscript_recargar(nombre, err, sizeof err);
    kconexion_auditar(c, orden, nombre, !fallo, fallo ? err : "");
    if (fallo) {
        kresponder_error(c, fallo, "%s", err);
        return;
    }
    LOG_INFO("%s %s (requested by PID %d)", orden, nombre, (int)c->pid);
    kresponder_ok(c, NULL);
}

void korden_shutdown(KConexionD* c, const KPeticion* p) {
    (void)p;
    LOG_INFO("Shutdown requested by PID %d", (int)c->pid);
    kconexion_auditar(c, "shutdown", "", true, "");
    kresponder_ok(c, NULL);
    kdemonio_parar();
}

// ============================================================================
// Estado global
// ============================================================================

bool korden_clave_revisar(KConexionD* c, const KPeticion* p, KPregunta* q) {
    (void)q;
    if (kclave_valida(p->argv[1])) return true;
    kresponder_error(c, "key", "invalid key: use letters, digits, '.', '_' and '-' (at most %d)", KCLAVE_MAX);
    return false;
}

// extra: ,"changed":true... o "".
static void responder_valor(KConexionD* c, const char* clave, const char* extra) {
    char* json = NULL;
    uint64_t version = 0;
    bool existe = keg_leer(clave, &json, &version) == KEG_OK;
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_printf(&b, ",\"exists\":%s,\"value\":%s,\"key_version\":%llu%s", existe ? "true" : "false",
                    existe ? json : "null", (unsigned long long)version, extra);
    krespuesta_enviar(c, &b);
    free(json);
}

void korden_read(KConexionD* c, const KPeticion* p) {
    responder_valor(c, p->argv[1], "");
}

void korden_write(KConexionD* c, const KPeticion* p) {
    const char *clave = p->argv[1], *json = kpeticion_resto(p, 2);
    if (!json) {
        kresponder_error(c, "value", "missing value (JSON)");
        return;
    }
    KValue v;
    char perr[96];
    if (!json_parse(json, strlen(json), &v, perr, sizeof perr)) {
        kresponder_error(c, "value", "the value is not valid JSON: %s", perr);
        return;
    }
    // Se guarda normalizado (sin espacios de más).
    JsonBuf b;
    json_buf_init(&b);
    json_write(&b, v);
    dc_release(v);
    char dueno[KNOMBRE_MAX + 16];
    if (c->remota) snprintf(dueno, sizeof dueno, "remote.%s", c->remoto.nombre);
    else if (!kproceso_espacio(c, clave, dueno, sizeof dueno)) snprintf(dueno, sizeof dueno, "uid.%d", (int)c->uid);
    char err[256];
    if (keg_escribir(clave, b.data, dueno, err, sizeof err) == KEG_OK) {
        char extra[64];
        snprintf(extra, sizeof extra, ",\"key_version\":%llu", (unsigned long long)keg_version(clave));
        kresponder_ok(c, extra);
    } else {
        kresponder_error(c, "limit", "%s", err);
    }
    json_buf_free(&b);
}

void korden_delete(KConexionD* c, const KPeticion* p) {
    keg_borrar(p->argv[1]);
    kresponder_ok(c, NULL);
}

static void responder_espera(KConexionD* c, const char* clave, bool cambio) {
    responder_valor(c, clave, cambio ? ",\"changed\":true" : ",\"changed\":false");
}

// wait CLAVE VERSION SEGUNDOS
void korden_wait(KConexionD* c, const KPeticion* p) {
    const char* clave = p->argv[1];
    uint64_t version = p->argv[2] ? strtoull(p->argv[2], NULL, 10) : 0;
    long segundos = p->argc > 3 ? strtol(p->argv[3], NULL, 10) : 30;
    if (segundos < 0) segundos = 0;
    if (segundos > ESPERA_MAX_S) segundos = ESPERA_MAX_S;
    bool cambio = keg_version(clave) != version;
    if (cambio || segundos == 0) {
        responder_espera(c, clave, cambio);
        return;
    }
    snprintf(c->espera_clave, sizeof c->espera_clave, "%s", clave);
    c->espera_version = version;
    c->espera_limite_ms = kahora_ms() + segundos * 1000;
}

bool korden_wait_terminar(KConexionD* c, long long ahora) {
    if (!c->espera_limite_ms) return false;
    // Le pudieron quitar el permiso mientras esperaba.
    if (c->remota && !kconexion_puede(c, "state.read", c->espera_clave)) {
        c->espera_limite_ms = 0;
        kresponder_error(c, "no_permission", "the remote token \"%s\" has no permission to read \"%s\"",
                         c->remoto.nombre, c->espera_clave);
        return true;
    }
    bool cambio = keg_version(c->espera_clave) != c->espera_version;
    if (!cambio && ahora < c->espera_limite_ms) return false;
    if (c->remota) {
        // Con los permisos de ahora, y no los de hace un segundo.
        if (!kremota_vigente(c)) return true;
        if (!kconexion_puede(c, "state.read", c->espera_clave)) return korden_wait_terminar(c, ahora);
    }
    c->espera_limite_ms = 0;
    responder_espera(c, c->espera_clave, cambio);
    return true;
}

// ============================================================================
// Módulos
// ============================================================================

// Una conexión remota solo ve los módulos que puede usar.
static bool modulo_visible(const char* modulo, void* conexion) {
    const KConexionD* c = conexion;
    return !c->remota || kconexion_puede(c, "modules.use", modulo);
}

void korden_modules(KConexionD* c, const KPeticion* p) {
    (void)p;
    JsonBuf b;
    json_buf_init(&b);
    kmodulos_json(&b, modulo_visible, c);
    if (b.data) kconexion_responder(c, b.data);
    json_buf_free(&b);
}

bool korden_modulo_revisar(KConexionD* c, const KPeticion* p, KPregunta* q) {
    (void)q;
    if (p->argc < 3) {
        kresponder_error(c, "usage", "usage: %s", strcmp(p->argv[0], "module_call") == 0
                                                      ? "module_call MODULE FUNCTION [JSON_ARRAY]"
                                                      : "module_get MODULE VARIABLE");
        return false;
    }
    if (!knombre_valido(p->argv[1])) {
        kresponder_error(c, "usage", "invalid module name");
        return false;
    }
    return true;
}

// Una petición a un script, a nombre de esta conexión; NULL si no hay memoria (ya respondió).
static KLlamada* llamada(KConexionD* c, KLlamadaTipo tipo, const char* script, const char* nombre, const char* args) {
    KLlamada* ll = kllamada_nueva(tipo, script, nombre, args);
    if (ll) ll->conexion = c->id;
    else kresponder_error(c, "error", "out of memory");
    return ll;
}

// Va a la cola del módulo; la respuesta llega después (kprotocolo_entregar_modulos).
static void pedir_a_modulo(KConexionD* c, KLlamadaTipo tipo, const KPeticion* p, const char* args) {
    KLlamada* ll = llamada(c, tipo, p->argv[1], p->argv[2], args);
    if (!ll) return;
    // Sin saber quién es no se llama: el módulo creería que no viene de nadie.
    if (tipo == KLL_LLAMAR && !(ll->quien = kconexion_quien(c))) {
        kllamada_soltar(ll);
        kresponder_error(c, "error", "out of memory");
        return;
    }
    // Quien solo mira (sin modules.use: ver la tabla de protocolo.c) no cuenta como llamada.
    ll->sin_contar = !kconexion_puede(c, "modules.use", p->argv[1]);
    pthread_mutex_lock(&D.lock);
    bool en_cola = kmodulo_encolar(ll);
    pthread_mutex_unlock(&D.lock);
    if (en_cola) {
        c->esperando_modulo = true;
        return;
    }
    kresponder_llamada(c, ll);
    kllamada_soltar(ll);
}

void korden_module_get(KConexionD* c, const KPeticion* p) {
    pedir_a_modulo(c, KLL_LEER, p, NULL);
}

void korden_module_call(KConexionD* c, const KPeticion* p) {
    const char* args = kpeticion_resto(p, 3);
    if (args && strlen(args) > KMODULO_VALOR_MAX) kresponder_error(c, "limit", "the arguments are too large");
    else pedir_a_modulo(c, KLL_LLAMAR, p, args);
}

// ============================================================================
// Memoria de las VMs (memoria.c)
// ============================================================================

void korden_memory(KConexionD* c, const KPeticion* p) {
    (void)p;
    JsonBuf b;
    json_buf_init(&b);
    kmemoria_resumen_json(&b);
    if (b.data) kconexion_responder(c, b.data);
    json_buf_free(&b);
}

// valor: el JSON que se pone, o NULL para leer.
static void pedir_memoria(KConexionD* c, const KPeticion* p, const char* valor) {
    if (!knombre_valido(p->argv[1])) {
        kresponder_error(c, "usage", "invalid script name");
        return;
    }
    const char* variable = p->argv[2] ? p->argv[2] : "";
    if (strlen(variable) >= KEXPORT_MAX) {
        kresponder_error(c, "usage", "the variable name is too long");
        return;
    }
    if (valor && strlen(valor) > KMEMORIA_VALOR_MAX) {
        kresponder_error(c, "limit", "the value is too large");
        return;
    }
    KLlamada* ll = llamada(c, valor ? KLL_MEM_PONER : KLL_MEM_LEER, p->argv[1], variable, valor);
    if (!ll) return;
    ll->sin_contar = true;   // no es una llamada al módulo
    if (valor) LOG_INFO("PID %d (uid %d): memory_set %s %s", (int)c->pid, (int)c->uid, p->argv[1], variable);
    if (!kmodulos_pedir_memoria(ll)) {
        c->esperando_modulo = true;   // la entrega kprotocolo_entregar_modulos
        return;
    }
    kresponder_llamada(c, ll);
    kllamada_soltar(ll);
}

void korden_memory_get(KConexionD* c, const KPeticion* p) {
    if (p->argc < 2) kresponder_error(c, "usage", "usage: memory_get SCRIPT [VARIABLE]");
    else pedir_memoria(c, p, NULL);
}

void korden_memory_set(KConexionD* c, const KPeticion* p) {
    if (p->argc < 4) kresponder_error(c, "usage", "usage: memory_set SCRIPT VARIABLE JSON");
    else pedir_memoria(c, p, kpeticion_resto(p, 3));
}
