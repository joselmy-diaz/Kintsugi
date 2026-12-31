// Qué se hace con cada línea que llega: se parte una vez, se busca en la tabla de
// órdenes, se miran los límites y los permisos (con polkit si hace falta) y se
// ejecuta. Una orden nueva es una línea de ORDENES y su función.
#define _GNU_SOURCE
#include "protocolo.h"
#include "logging.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PETICIONES_POR_SEGUNDO 100
// module_get y module_call: cada conexión tiene una sola en curso y la cola
// del módulo ya frena (busy), así que el tope puede ser más alto. Sigue
// habiendo uno para que un cliente no ocupe el hilo principal sin límite.
#define PETICIONES_MODULO_POR_SEGUNDO 2000

// ============================================================================
// Las órdenes
// ============================================================================

// Una conexión remota puede pedir el estado global y los módulos: nada de
// delegate, inherit, run, request, memoria, control ni polkit.
static const KOrden ORDENES[] = {
    { "hello", korden_hello, .remota = true },
    // Las de la pasarela: ver admitida.
    { .nombre = "remote", .ejecutar = korden_remote, .de_pasarela = true, .secreta = true },
    { .nombre = "pair", .ejecutar = korden_pair, .de_pasarela = true, .secreta = true },
    { .nombre = "pairing", .ejecutar = korden_pairing, .de_pasarela = true },
    { .nombre = "pair-request", .ejecutar = korden_pair_request, .de_pasarela = true },
    // El token es el permiso: solo lo tiene quien lo creó, con la contraseña de administrador.
    { .nombre = "pair-open", .ejecutar = korden_pair_open, .secreta = true },
    { .nombre = "pair-offer", .ejecutar = korden_pair_offer, .secreta = true },

    // Cómo se llama cada equipo emparejado: solo para enseñarlo.
    { .nombre = "pair-names", .ejecutar = korden_pair_names },

    // Con scripts.view o si polkit lo aprueba.
    { "status", korden_status, .permiso = "scripts.view", .accion = KACCION_VER, .aprobada = KAPR_VER },
    { "logs", korden_logs, korden_script_revisar, .permiso = "scripts.view", .accion = KACCION_VER, .aprobada = KAPR_VER },
    { "follow", korden_follow, korden_script_revisar, .permiso = "scripts.view", .accion = KACCION_VER, .aprobada = KAPR_VER },
    { "permissions", korden_permissions, .permiso = "scripts.view", .accion = KACCION_VER, .aprobada = KAPR_VER },

    { "people", korden_people, .permiso = "scripts.view", .accion = KACCION_VER, .aprobada = KAPR_VER },
    { "audit", korden_audit, .permiso = "scripts.view", .accion = KACCION_VER, .aprobada = KAPR_VER },

    // Memoria, discos, procesos y servicios, sin cambiar nada (demonio/sistema.h).
    { "system", korden_system, .permiso = "system.view", .accion = KACCION_VER, .aprobada = KAPR_VER },

    // Cada vez, salvo con scripts.control sobre ese script; ningún permiso da shutdown.
    { "start", korden_control, korden_script_revisar, .permiso = "scripts.control", .objetivo = 1, .accion = KACCION_CONTROLAR },
    { "stop", korden_control, korden_script_revisar, .permiso = "scripts.control", .objetivo = 1, .accion = KACCION_CONTROLAR },
    { "reload", korden_control, korden_script_revisar, .permiso = "scripts.control", .objetivo = 1, .accion = KACCION_CONTROLAR },
    { "shutdown", korden_shutdown, .accion = KACCION_CONTROLAR },

    { "memory", korden_memory, .permiso = "memory.read", .accion = KACCION_MEMORIA, .aprobada = KAPR_MEMORIA },
    { "memory_get", korden_memory_get, .permiso = "memory.read", .objetivo = 1, .accion = KACCION_MEMORIA,
      .aprobada = KAPR_MEMORIA },
    { "memory_set", korden_memory_set, .permiso = "memory.write", .objetivo = 1, .accion = KACCION_MEMORIA,
      .aprobada = KAPR_MEMORIA },

    // La acción de polkit la pone su `revisar`, según lo que se pida.
    { "request", korden_request, .revisar = korden_request_revisar },
    { "run", korden_run, .revisar = korden_run_revisar },
    // El pase es el permiso: lo comprueban ellas.
    { .nombre = "delegate", .ejecutar = korden_delegate },
    { .nombre = "inherit", .ejecutar = korden_inherit },

    { "read", korden_read, korden_clave_revisar, .permiso = "state.read", .objetivo = 1, .verbo = "read", .remota = true },
    { "write", korden_write, korden_clave_revisar, .permiso = "state.write", .objetivo = 1, .verbo = "write",
      .remota = true },
    { "delete", korden_delete, korden_clave_revisar, .permiso = "state.delete", .objetivo = 1, .verbo = "delete",
      .remota = true },
    { "wait", korden_wait, korden_clave_revisar, .permiso = "state.read", .objetivo = 1, .verbo = "read", .remota = true },

    // Solo las remotas: ver y cambiar quién entra. Los cambios los comprueba otra vez el ayudante, con root.
    { "admin", korden_admin, .permiso = KPERMISO_ADMIN, .verbo = "administer", .remota = true, .secreta = true },

    // Una terminal para otro equipo. Cada tecla es una orden: su límite es el de los módulos.
    { "terminal", korden_terminal, .permiso = KPERMISO_TERMINAL, .verbo = "open a terminal", .remota = true, .de_modulo = true,
      .secreta = true },

    { "modules", korden_modules, .remota = true },
    // Leer (no llamar) también vale en una conexión que ya pasó la
    // autorización de ver (status, logs...): la usan los editores (la
    // extensión de VS Code) para mostrar los datos de un módulo.
    { "module_get", korden_module_get, korden_modulo_revisar, .permiso = "modules.use", .objetivo = 1,
      .verbo = "use the module", .aprobada = KAPR_VER, .remota = true, .de_modulo = true },
    { "module_call", korden_module_call, korden_modulo_revisar, .permiso = "modules.use", .objetivo = 1,
      .verbo = "use the module", .remota = true, .de_modulo = true },
};

static const KOrden* orden_llamada(const char* nombre) {
    for (size_t i = 0; i < sizeof ORDENES / sizeof *ORDENES; i++)
        if (strcmp(ORDENES[i].nombre, nombre) == 0) return &ORDENES[i];
    return NULL;
}

// ============================================================================
// Peticiones
// ============================================================================

static bool espacio(char ch) {
    return ch == ' ' || ch == '\t';
}

// NULL si no hay memoria. Una línea en blanco tiene argc 0.
static KPeticion* peticion_nueva(const char* linea) {
    while (espacio(*linea)) linea++;
    size_t n = strlen(linea) + 1;
    KPeticion* p = malloc(sizeof *p + 2 * n);
    if (!p) return NULL;
    memset(p, 0, sizeof *p);
    char* copia = (char*)(p + 1);
    p->linea = memcpy(copia, linea, n);
    p->partes = memcpy(copia + n, linea, n);
    for (char* q = p->partes; *q && p->argc < KARGS_MAX;) {
        while (espacio(*q)) q++;
        if (!*q) break;
        p->argv[p->argc++] = q;
        while (*q && !espacio(*q)) q++;
        if (*q) *q++ = '\0';
    }
    if (p->argc) p->orden = orden_llamada(p->argv[0]);
    return p;
}

void kpeticion_liberar(KPeticion* p) {
    if (p && p->orden && p->orden->secreta) {
        size_t n = strlen(p->linea) + 1;
        explicit_bzero(p + 1, 2 * n);   // las dos copias
    }
    free(p);
}

const char* kpeticion_resto(const KPeticion* p, int i) {
    return i < p->argc ? p->linea + (p->argv[i] - p->partes) : NULL;
}

// ============================================================================
// Autorización
// ============================================================================

// Una pregunta a polkit, que contesta un hilo aparte (puede tardar lo que tarde
// la persona). La petición espera en la conexión.
typedef struct {
    uint64_t conexion;
    pid_t    pid;
    uint64_t inicio;
    uid_t    uid;
    char     accion[64];
    char     script[512];
    char*    permisos;          // entero: lo que no se muestra no se puede conceder
    KAut     resultado;
    char     err[256];
} Autorizacion;

static void autorizacion_liberar(Autorizacion* a) {
    if (a) free(a->permisos);
    free(a);
}

static void* hilo_aut(void* arg) {
    Autorizacion* a = arg;
    const char* detalles[] = { "script", a->script, "permissions", a->permisos, NULL };
    a->resultado = kpolkit_comprobar(a->pid, a->inicio, a->uid, a->accion, detalles, true, a->err, sizeof a->err);
    ssize_t n;
    do n = write(D.aut[1], &a, sizeof a); while (n < 0 && errno == EINTR);
    if (n != sizeof a) autorizacion_liberar(a);
    return NULL;
}

// Pregunta a polkit. false (ya respondió) si no pudo: la petición no espera.
static bool preguntar(KConexionD* c, const KPregunta* q, bool con_texto) {
    Autorizacion* a = calloc(1, sizeof *a);
    // Sin el texto de lo que se concede no se pregunta.
    if (!a || (con_texto && !q->texto.data) || !(a->permisos = strdup(q->texto.data ? q->texto.data : ""))) {
        free(a);
        kresponder_error(c, "error", "out of memory");
        return false;
    }
    a->conexion = c->id;
    a->pid = c->pid;
    a->inicio = c->inicio;
    a->uid = c->uid;
    snprintf(a->accion, sizeof a->accion, "%s", q->accion);
    // El nombre sale de la línea de órdenes del proceso, que la elige él: el
    // PID deja comprobar quién pide de verdad (ps, la lista de procesos).
    const char* script = q->script ? q->script : c->script[0] ? c->script : "kintsugictl";
    snprintf(a->script, sizeof a->script, "%.480s (PID %d)", script, (int)c->pid);
    pthread_t hilo;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    bool ok = pthread_create(&hilo, &attr, hilo_aut, a) == 0;
    pthread_attr_destroy(&attr);
    if (!ok) {
        autorizacion_liberar(a);
        kresponder_error(c, "error", "could not request the authorization");
    }
    return ok;
}

// Le falta el permiso de la tabla, y no es de los que se preguntan.
static void negar(KConexionD* c, const KOrden* o, const char* objetivo) {
    if (c->remota) {
        if (kconexion_auditar(c, o->permiso, objetivo, false, "no permission"))
            LOG_WARN("remote %s: denied %s %s", c->remoto.nombre, o->permiso, objetivo);
        kresponder_error(c, "no_permission", "the remote token \"%s\" has no permission to %s%s%s%s", c->remoto.nombre, o->verbo,
                         o->objetivo ? " \"" : "", o->objetivo ? objetivo : "", o->objetivo ? "\"" : "");
        return;
    }
    const char* barra = strrchr(c->script, '/');
    const char* script = barra ? barra + 1 : c->script[0] ? c->script : "this program";
    kresponder_error(c, "no_permission",
                     "%s has no permission to %s \"%s\". Declare  !# permission %s \"%s\"  in the script.",
                     script, o->verbo, objetivo, o->permiso, objetivo);
    LOG_WARN("PID %d: denied %s %s", (int)c->pid, o->permiso, objetivo);
}

typedef enum { PASA, PREGUNTA, RESPONDIDA } Veredicto;

// La única decisión sobre si una orden se ejecuta.
static Veredicto autorizar(KConexionD* c, const KPeticion* p, KPregunta* q) {
    const KOrden* o = p->orden;
    if (o->revisar && !o->revisar(c, p, q)) return RESPONDIDA;
    if (!q->accion) q->accion = o->accion;
    if (!o->permiso && !q->accion) return PASA;   // no hace falta nada
    const char* objetivo = o->objetivo && p->argv[o->objetivo] ? p->argv[o->objetivo] : "*";
    if ((c->aprobado & o->aprobada) || kconexion_puede(c, o->permiso, objetivo)) return PASA;
    if (q->accion) return PREGUNTA;
    negar(c, o, objetivo);
    return RESPONDIDA;
}

// ============================================================================
// Despacho
// ============================================================================

// Lo que lleva pedido en este segundo; de un equipo remoto, por todas sus conexiones.
static int pedidas(const KConexionD* c, bool de_modulo) {
    int n = 0;
    for (size_t i = 0; i < D.n_conexiones; i++) {
        const KConexionD* o = D.conexiones[i];
        if (o == c || (c->remota && kremota_mismo(o, c->remoto.nombre) && o->segundo == c->segundo))
            n += de_modulo ? o->peticiones_modulo : o->peticiones;
    }
    return n;
}

static bool dentro_del_limite(KConexionD* c, bool de_modulo) {
    time_t ahora = time(NULL);
    if (ahora != c->segundo) {
        c->segundo = ahora;
        c->peticiones = c->peticiones_modulo = 0;
    }
    int tope = de_modulo ? PETICIONES_MODULO_POR_SEGUNDO : PETICIONES_POR_SEGUNDO;
    ++*(de_modulo ? &c->peticiones_modulo : &c->peticiones);
    if (pedidas(c, de_modulo) <= tope) return true;
    kresponder_error(c, "limit", "too many requests (at most %d per second)", tope);
    return false;
}

// ¿Se atiende esta línea? Si no, ya respondió (una en blanco no lleva respuesta).
static bool admitida(KConexionD* c, const KPeticion* p) {
    const KOrden* o = p->orden;
    if (!dentro_del_limite(c, o && o->de_modulo)) return false;
    if (p->argc) c->ordenes++;
    // remote y pair lo comprueban ellas: quién puede, y que sea la primera orden.
    bool de_pasarela = o && o->de_pasarela;
    if (c->remota && !de_pasarela) {
        if (!kremota_vigente(c)) return false;
        if (p->argc && (!o || !o->remota)) {
            kresponder_error(c, "remote", "not available to remote connections");
            return false;
        }
    } else if (D.op.pasarela_uid >= 0 && (long)c->uid == D.op.pasarela_uid && p->argc && !de_pasarela &&
               !(o && o->ejecutar == korden_hello)) {
        // La pasarela no tiene permisos propios: o abre una conexión remota, o empareja, o nada.
        kresponder_error(c, "remote", "the gateway must start the connection with remote TOKEN");
        return false;
    }
    if (!p->argc) return false;
    if (!o) kresponder_error(c, "command", "unknown command: %s", p->argv[0]);
    return o != NULL;
}

// Se queda con la petición.
static void procesar(KConexionD* c, KPeticion* p) {
    if (admitida(c, p)) {
        KPregunta q = { 0 };
        json_buf_init(&q.texto);
        Veredicto v = autorizar(c, p, &q);
        if (v == PREGUNTA && preguntar(c, &q, !p->orden->accion)) {
            c->pendiente = p;
            p = NULL;
        } else if (v == PASA) {
            p->orden->ejecutar(c, p);
        }
        json_buf_free(&q.texto);
    }
    kpeticion_liberar(p);
}

static bool esperando(const KConexionD* c) {
    return c->pendiente || c->espera_limite_ms || c->esperando_modulo || c->esperando_ayudante;
}

void kprotocolo_atender(KConexionD* c) {
    while (!esperando(c) && !c->cerrar) {
        char* nl = c->entrada_len ? memchr(c->entrada, '\n', c->entrada_len) : NULL;
        if (!nl) break;
        *nl = '\0';
        size_t len = strlen(c->entrada);
        if (len && c->entrada[len - 1] == '\r') c->entrada[len - 1] = '\0';
        KPeticion* p = peticion_nueva(c->entrada);
        size_t usado = (size_t)(nl - c->entrada) + 1;
        memmove(c->entrada, nl + 1, c->entrada_len - usado);
        c->entrada_len -= usado;
        if (p) procesar(c, p);
        else kresponder_error(c, "error", "out of memory");
    }
    // El cliente ya no manda más y no queda nada por contestarle.
    if (c->fin_entrada && !esperando(c)) c->cerrar = true;
}

// La conexión que esperaba esta respuesta de polkit; NULL si ya no está.
static KConexionD* quien_espera(const Autorizacion* a) {
    for (size_t i = 0; i < D.n_conexiones; i++)
        if (D.conexiones[i]->id == a->conexion) return D.conexiones[i]->pendiente ? D.conexiones[i] : NULL;
    return NULL;
}

void kprotocolo_resultados_aut(void) {
    Autorizacion* a;
    while (read(D.aut[0], &a, sizeof a) == sizeof a) {
        KConexionD* c = quien_espera(a);
        if (c) {
            KPeticion* p = c->pendiente;
            c->pendiente = NULL;
            if (a->resultado == KAUT_SI) {
                c->aprobado |= p->orden->aprobada;
                p->orden->ejecutar(c, p);
            } else if (a->resultado == KAUT_NO) {
                LOG_WARN("PID %d: authorization denied (%s)", (int)a->pid, a->accion);
                kconexion_auditar(c, p->argv[0], p->argc > 1 ? p->argv[1] : "", false, "authorization denied");
                kresponder_error(c, "denied", "Authorization was not granted%s%s", a->err[0] ? ": " : "", a->err);
            } else {
                LOG_ERROR("polkit: %s", a->err);
                kresponder_error(c, "polkit", "Could not check the authorization: %s", a->err);
            }
            kpeticion_liberar(p);
            kprotocolo_atender(c);
        }
        autorizacion_liberar(a);
    }
}

void kprotocolo_descartar_aut(void) {
    Autorizacion* a;
    while (read(D.aut[0], &a, sizeof a) == sizeof a) autorizacion_liberar(a);
}
