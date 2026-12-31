// Los permisos de los procesos conectados, mientras viven: los que piden
// (request), los del token de una app (run) y los que pasan a sus hijos
// (delegate, inherit).
#define _GNU_SOURCE
#include "protocolo.h"
#include <pwd.h>
#include "demonio/cliente.h"
#include "demonio/estado_global.h"
#include "logging.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

static KProceso* proceso_de(const KConexionD* c, bool crear) {
    for (size_t i = 0; i < D.n_procesos; i++) {
        KProceso* p = D.procesos[i];
        if (p->pid == c->pid && p->inicio == c->inicio) return p;
    }
    if (!crear) return NULL;
    void* lista = realloc(D.procesos, (D.n_procesos + 1) * sizeof *D.procesos);
    KProceso* p = lista ? calloc(1, sizeof *p) : NULL;
    if (lista) D.procesos = lista;
    if (!p) return NULL;
    p->pid = c->pid;
    p->inicio = c->inicio;
    p->uid = c->uid;
    snprintf(p->script, sizeof p->script, "%s", c->script);
    D.procesos[D.n_procesos++] = p;
    return p;
}

// Si no queda ninguna conexión del proceso, se olvidan sus permisos y se
// borra su espacio temporal: no se guarda nada de él.
void kproceso_soltar(pid_t pid, uint64_t inicio) {
    for (size_t i = 0; i < D.n_conexiones; i++)
        if (D.conexiones[i]->pid == pid && D.conexiones[i]->inicio == inicio) return;
    for (size_t i = 0; i < D.n_procesos; i++) {
        KProceso* p = D.procesos[i];
        if (p->pid != pid || p->inicio != inicio) continue;
        if (p->n_permisos > 0) LOG_INFO("Temporary permissions of PID %d removed (it finished)", (int)pid);
        D.procesos[i] = D.procesos[--D.n_procesos];
        free(p);
        break;
    }
    char dueno[32];
    snprintf(dueno, sizeof dueno, "tmp.%d", (int)pid);
    keg_borrar_dueno(dueno);
}

const char* kproceso_espacio(const KConexionD* c, const char* clave, char* dueno, size_t size) {
    // Una conexión remota no lo tiene: su PID es el de la pasarela, el mismo para todas.
    if (c->remota) return NULL;
    snprintf(dueno, size, "tmp.%d", (int)c->pid);
    size_t n = strlen(dueno);
    return strncmp(clave, dueno, n) == 0 && clave[n] == '.' ? dueno : NULL;
}

bool kconexion_puede(const KConexionD* c, const char* permiso, const char* objetivo) {
    // Una conexión remota tiene los que le da access.json (o su token) y nada más.
    if (c->remota) return kpermiso_cubre(c->remoto.permisos, c->remoto.n_permisos, permiso, objetivo);
    if (c->uid == 0) return true;
    char dueno[32];
    if (permiso && !strncmp(permiso, "state.", 6) && objetivo && kproceso_espacio(c, objetivo, dueno, sizeof dueno))
        return true;
    KProceso* p = proceso_de(c, false);
    return p && kpermiso_cubre(p->permisos, p->n_permisos, permiso, objetivo);
}

// El nombre de un usuario de este equipo. Se guarda el último: hay uno por llamada a un módulo.
static const char* usuario(uid_t uid) {
    static uid_t ultimo = (uid_t)-1;
    static char nombre[KNOMBRE_MAX + 1];
    if (uid == ultimo && nombre[0]) return nombre;
    struct passwd pw, *hay = NULL;
    char buf[2048];
    if (getpwuid_r(uid, &pw, buf, sizeof buf, &hay) == 0 && hay) snprintf(nombre, sizeof nombre, "%.*s", KNOMBRE_MAX, pw.pw_name);
    else snprintf(nombre, sizeof nombre, "%u", (unsigned)uid);
    ultimo = uid;
    return nombre;
}

KQuien* kconexion_quien(KConexionD* c) {
    if (c->remota) {
        // El mismo para todas sus llamadas: así kremota_caducar llega a las que están en cola.
        if (!c->remoto_quien) {
            c->remoto_quien = kquien_nuevo(KQUIEN_REMOTO, c->remoto.nombre, false, c->remoto.permisos,
                                           c->remoto.n_permisos, NULL);
            if (c->remoto_quien)
                snprintf(c->remoto_quien->equipo, sizeof c->remoto_quien->equipo, "%s", knombres_de(c->remoto.nombre));
        }
        return c->remoto_quien ? kquien_compartir(c->remoto_quien) : NULL;
    }
    KProceso* p = proceso_de(c, false);
    KPermiso todos[KPERMISOS_MAX + 1];
    size_t n = p ? p->n_permisos : 0;
    if (n) memcpy(todos, p->permisos, n * sizeof *todos);
    // Lo que polkit ya le dejó ver en esta conexión.
    if (c->aprobado & KAPR_VER) todos[n++] = (KPermiso){ "scripts.view", "" };
    return kquien_nuevo(KQUIEN_USUARIO, usuario(c->uid), c->uid == 0, todos, n, NULL);
}

bool kconexion_auditar(const KConexionD* c, const char* accion, const char* objetivo, bool hecho, const char* motivo) {
    char quien[KNOMBRE_MAX + 16];
    snprintf(quien, sizeof quien, "%s.%s", c->remota ? "remote" : "user", c->remota ? c->remoto.nombre : usuario(c->uid));
    return kauditar(quien, "", accion, objetivo, hecho, motivo);
}

void kprocesos_json(JsonBuf* b) {
    json_buf_puts(b, "[");
    bool primero = true;
    for (size_t i = 0; i < D.n_procesos; i++) {
        KProceso* p = D.procesos[i];
        if (p->n_permisos == 0) continue;
        if (!primero) json_buf_puts(b, ",");
        primero = false;
        json_buf_printf(b, "{\"pid\":%d,\"uid\":%d,\"script\":", (int)p->pid, (int)p->uid);
        json_put_string(b, p->script[0] ? p->script : "kintsugictl");
        json_buf_puts(b, ",\"permissions\":");
        kpermisos_json(b, p->permisos, p->n_permisos);
        json_buf_puts(b, "}");
    }
    json_buf_puts(b, "]");
}

// ============================================================================
// request y run
// ============================================================================

static const char* alcance_de(const char* texto) {
    return strcmp(texto, "-") == 0 ? "" : texto;
}

static bool lo_tiene(const KProceso* p, const char* permiso, const char* alcance) {
    for (size_t i = 0; p && i < p->n_permisos; i++)
        if (!strcmp(p->permisos[i].permiso, permiso) && !strcmp(p->permisos[i].alcance, alcance)) return true;
    return false;
}

// false si ya lo tenía o no cabe.
static bool dar(KProceso* p, const char* permiso, const char* alcance) {
    if (lo_tiene(p, permiso, alcance) || p->n_permisos >= KPERMISOS_MAX) return false;
    KPermiso* nuevo = &p->permisos[p->n_permisos++];
    snprintf(nuevo->permiso, sizeof nuevo->permiso, "%s", permiso);
    snprintf(nuevo->alcance, sizeof nuevo->alcance, "%s", alcance);
    return true;
}

// Añade un permiso al texto que enseña polkit.
static void describir_permiso(JsonBuf* b, const char* permiso, const char* alcance) {
    if (b->len) json_buf_puts(b, "; ");
    json_buf_puts(b, kpermiso_descripcion(permiso));
    if (*alcance) json_buf_puts(b, " ");
    json_buf_puts(b, alcance);
}

// Pares PERMISO ALCANCE desde argv[desde], todos válidos (si no, responde).
static bool pares_validos(KConexionD* c, const KPeticion* p, int desde) {
    for (int i = desde; i < p->argc; i += 2) {
        char err[256];
        if (kpermiso_valido(p->argv[i], alcance_de(p->argv[i + 1]), err, sizeof err)) continue;
        kresponder_error(c, "permission", "%s", err);
        return false;
    }
    return true;
}

// Da al proceso los pares desde argv[desde] y responde con los que tiene.
static void conceder(KConexionD* c, const KPeticion* p, int desde) {
    KProceso* proceso = proceso_de(c, true);
    if (!proceso) {
        kresponder_error(c, "error", "out of memory");
        return;
    }
    JsonBuf lista;
    json_buf_init(&lista);
    for (int i = desde; i < p->argc; i += 2) {
        const char* alcance = alcance_de(p->argv[i + 1]);
        if (dar(proceso, p->argv[i], alcance))
            json_buf_printf(&lista, "%s%s %s", lista.len ? ", " : "", p->argv[i], alcance);
    }
    LOG_INFO("Temporary permissions for PID %d (%s): %s", (int)c->pid,
             c->script[0] ? c->script : "kintsugictl", lista.data ? lista.data : "");
    json_buf_free(&lista);
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"granted\":");
    kpermisos_json(&b, proceso->permisos, proceso->n_permisos);
    krespuesta_enviar(c, &b);
}

bool korden_request_revisar(KConexionD* c, const KPeticion* p, KPregunta* q) {
    if (p->argc < 3 || p->argc % 2 != 1) {
        kresponder_error(c, "usage", "usage: request PERMISSION SCOPE [PERMISSION SCOPE ...]");
        return false;
    }
    if (!pares_validos(c, p, 1)) return false;
    const KProceso* proceso = proceso_de(c, false);
    bool admin = false, faltan = false;
    for (int i = 1; i < p->argc; i += 2) {
        const char* permiso = p->argv[i];
        const char* alcance = alcance_de(p->argv[i + 1]);
        if (!strcmp(permiso, "scripts.control") || !strncmp(permiso, "memory.", 7)) admin = true;
        if (!lo_tiene(proceso, permiso, alcance)) faltan = true;
        describir_permiso(&q->texto, permiso, alcance);
    }
    if (!faltan) {
        kresponder_ok(c, ",\"already_granted\":true");
        return false;
    }
    q->accion = admin ? KACCION_TEMPORAL_ADMIN : KACCION_TEMPORAL;
    return true;
}

void korden_request(KConexionD* c, const KPeticion* p) {
    conceder(c, p, 1);
}

// --- run NOMBRE: una app instalada en la sesión de quien la abre -----------

// El script instalado con su token válido, o NULL (con el error ya enviado).
static KScript* app_instalada(KConexionD* c, const char* nombre) {
    if (!nombre || !knombre_valido(nombre)) {
        kresponder_error(c, "usage", "usage: run NAME");
        return NULL;
    }
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(nombre);
    bool valido = s && s->token_ok && s->estado != KS_TOKEN_NO_VALIDO;
    bool app = valido && s->modulo.declara.app;
    pthread_mutex_unlock(&D.lock);
    if (!s) kresponder_error(c, "not_found", "no script named \"%s\" is installed", nombre);
    else if (!valido) kresponder_error(c, "invalid_token", "the token of \"%s\" is not valid: %s", nombre, s->motivo);
    else if (!app) kresponder_error(c, "not_app", "\"%s\" is not an app (it has no  !# app ): it runs in the daemon", nombre);
    return app ? s : NULL;
}

bool korden_run_revisar(KConexionD* c, const KPeticion* p, KPregunta* q) {
    const KScript* s = app_instalada(c, p->argv[1]);
    if (!s) return false;
    // Sin permisos en su token no se da nada: no hay qué preguntar. Con
    // permisos sí, porque `run NOMBRE` lo puede mandar cualquier programa del
    // usuario y se quedaría con ellos.
    if (s->token.n_permisos == 0) return true;
    // La puso este demonio en la pantalla (daemon.screen): ya se comprobó quién lo pidió.
    if (!c->remota && kpantalla_es(c->pid, c->inicio, s->nombre)) return true;
    for (size_t i = 0; i < s->token.n_permisos; i++)
        describir_permiso(&q->texto, s->token.permisos[i].permiso, s->token.permisos[i].alcance);
    q->script = p->argv[1];   // para polkit, la app (no la ruta de kintsugictl)
    q->accion = KACCION_APP;
    return true;
}

// Ya autorizado: el proceso recibe los permisos del token de la app.
void korden_run(KConexionD* c, const KPeticion* p) {
    const char* nombre = p->argv[1];
    KScript* s = app_instalada(c, nombre);
    if (!s) return;
    KProceso* proceso = proceso_de(c, true);
    if (!proceso) {
        kresponder_error(c, "error", "out of memory");
        return;
    }
    char sha256_kbc[sizeof s->token.sha256_kbc];
    pthread_mutex_lock(&D.lock);
    snprintf(sha256_kbc, sizeof sha256_kbc, "%s", s->token.sha256_kbc);
    for (size_t i = 0; i < s->token.n_permisos; i++)
        dar(proceso, s->token.permisos[i].permiso, s->token.permisos[i].alcance);
    pthread_mutex_unlock(&D.lock);
    snprintf(proceso->script, sizeof proceso->script, "%s", nombre);
    LOG_INFO("PID %d runs the app %s (%zu permissions from its token)", (int)c->pid, nombre, proceso->n_permisos);
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"app\":");
    json_put_string(&b, nombre);
    json_buf_puts(&b, ",\"granted\":");
    kpermisos_json(&b, proceso->permisos, proceso->n_permisos);
    // El cliente solo ejecuta el .kbc con este sha256: el que aprobó el
    // administrador, no otro con el mismo nombre (KINTSUGI_DATA...).
    json_buf_puts(&b, ",\"sha256_kbc\":");
    json_put_string(&b, sha256_kbc);
    krespuesta_enviar(c, &b);
}

// ============================================================================
// delegate e inherit: los hijos heredan los permisos del padre
// ============================================================================

// Un proceso con permisos pide un pase (delegate) y lo da a sus hijos en
// KINTSUGI_GRANT (vm.run). El hijo pide sus permisos con él (inherit) y se le
// conceden sin polkit si desciende de ese proceso, es del mismo usuario y el
// padre ya tiene cada uno. El pase muere con el proceso que lo pidió.

void korden_delegate(KConexionD* c, const KPeticion* peticion) {
    (void)peticion;
    KProceso* p = proceso_de(c, false);
    if (!p || p->n_permisos == 0) {
        kresponder_error(c, "no_permission", "this process has no permissions to pass on");
        return;
    }
    if (!p->pase[0]) {
        unsigned char azar[32];
        size_t hecho = 0;
        while (hecho < sizeof azar) {
            ssize_t n = getrandom(azar + hecho, sizeof azar - hecho, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                kresponder_error(c, "error", "no random bytes: %s", strerror(errno));
                return;
            }
            hecho += (size_t)n;
        }
        for (size_t i = 0; i < sizeof azar; i++) snprintf(p->pase + 2 * i, 3, "%02x", azar[i]);
    }
    char extra[96];
    snprintf(extra, sizeof extra, ",\"grant\":\"%s\"", p->pase);
    kresponder_ok(c, extra);
}

// Compara sin cortar en la primera diferencia (no da pistas por el tiempo).
static bool pase_igual(const char* a, const char* b) {
    size_t la = strlen(a), lb = strlen(b);
    unsigned char d = la != lb;
    for (size_t i = 0; i < la && i < lb; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

// ¿Cubre el padre este permiso? Un alcance con comodines (home.*) tiene que
// ser igual a uno del padre (o el padre tener "*"): comparar dos patrones con
// fnmatch daría al hijo más de lo que tiene el padre.
static bool padre_cubre(const KProceso* padre, const char* permiso, const char* alcance) {
    if (!strpbrk(alcance, "*?[")) return kpermiso_cubre(padre->permisos, padre->n_permisos, permiso, alcance);
    for (size_t i = 0; i < padre->n_permisos; i++) {
        if (strcmp(padre->permisos[i].permiso, permiso) != 0) continue;
        const char* suyo = padre->permisos[i].alcance;
        if (!*suyo || !strcmp(suyo, "*") || !strcmp(suyo, alcance)) return true;
    }
    return false;
}

// ¿Es `hijo` descendiente de `padre`? (sube por /proc, como mucho 32 niveles)
static bool desciende_de(pid_t hijo, pid_t padre) {
    pid_t p = hijo;
    for (int i = 0; i < 32 && p > 1; i++) {
        p = kproceso_padre(p);
        if (p == padre) return true;
    }
    return false;
}

void korden_inherit(KConexionD* c, const KPeticion* p) {
    if (p->argc < 2 || p->argc % 2 != 0) {
        kresponder_error(c, "usage", "usage: inherit GRANT PERMISSION SCOPE [PERMISSION SCOPE ...]");
        return;
    }
    const char* pase = p->argv[1];
    KProceso* padre = NULL;
    if (strlen(pase) == 64) {
        for (size_t i = 0; i < D.n_procesos; i++)
            if (D.procesos[i]->pase[0] && pase_igual(D.procesos[i]->pase, pase)) padre = D.procesos[i];
    }
    if (!padre || padre->uid != c->uid || !desciende_de(c->pid, padre->pid) ||
        kproceso_inicio(padre->pid) != padre->inicio) {
        kresponder_error(c, "not_covered", "the grant is not valid for this process");
        return;
    }
    if (!pares_validos(c, p, 2)) return;
    for (int i = 2; i < p->argc; i += 2) {
        const char* alcance = alcance_de(p->argv[i + 1]);
        if (padre_cubre(padre, p->argv[i], alcance)) continue;
        kresponder_error(c, "not_covered", "PID %d does not have %s %s", (int)padre->pid, p->argv[i], alcance);
        return;
    }
    LOG_INFO("PID %d inherits permissions from PID %d", (int)c->pid, (int)padre->pid);
    conceder(c, p, 2);
}
