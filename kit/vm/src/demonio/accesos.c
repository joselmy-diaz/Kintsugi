// Los permisos de las conexiones remotas: access.json (demonio/acceso.h) por
// encima de los firmados en el token. Se vuelve a leer en cuanto cambia, así que
// lo que se da o se quita vale en la orden siguiente. Si no se puede leer, no
// entra nadie: es mejor que dar de más. Todo, del hilo principal, menos las carpetas
// compartidas: las miran los módulos, cada uno en su hilo.
#include "protocolo.h"
#include "demonio/cuentas.h"
#include "demonio/acceso.h"
#include "logging.h"
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static struct {
    KAcceso acceso;
    bool    leido, vale, hay;
    ino_t   ino;
    struct timespec mtime;
    time_t  intento;      // cuándo se leyó por última vez
    uint64_t version;     // sube cada vez que se lee
    int64_t anotado;      // el último cambio que ya está en audit.log
} A;
static pthread_mutex_t g_carpetas_mx = PTHREAD_MUTEX_INITIALIZER;   // para cambiar A.acceso y para leer sus carpetas

// Lo último apuntado se guarda (state/access.serial): lo que se cambie con el demonio
// parado se apunta al arrancar.
static void ruta_anotado(char* out, size_t size) {
    snprintf(out, size, "%s/access.serial", D.op.rutas.estado);
}

static void leer_anotado(void) {
    char ruta[PATH_MAX + 32];
    ruta_anotado(ruta, sizeof ruta);
    char* texto = kleer_archivo(ruta, 64, NULL, NULL, 0);
    A.anotado = texto ? strtoll(texto, NULL, 10) : 0;
    free(texto);
}

static void apuntar_cambios(void) {
    if (A.anotado == A.acceso.serie) return;
    if (A.anotado > A.acceso.serie || A.anotado < 0) A.anotado = 0;   // access.json empezó de nuevo
    for (size_t i = 0; i < A.acceso.n_cambios; i++) {
        const KCambio* c = &A.acceso.cambios[i];
        if (c->serie <= A.anotado) continue;
        LOG_INFO("%s %s (by %s)", c->accion, c->objetivo, c->por);
        char quien[80];
        // "remote.laptop": lo cambió un administrador desde otro equipo (instalador_remoto.c).
        snprintf(quien, sizeof quien, "%s%s", strncmp(c->por, "remote.", 7) == 0 ? "" : "user.", c->por);
        kauditar_hora(c->hora, quien, "", c->accion, c->objetivo, true, "");
    }
    A.anotado = A.acceso.serie;
    char ruta[PATH_MAX + 32], texto[32], err[256] = "";
    ruta_anotado(ruta, sizeof ruta);
    int n = snprintf(texto, sizeof texto, "%lld\n", (long long)A.anotado);
    if (!kescribir_atomico(ruta, texto, (size_t)n, 0600, err, sizeof err)) LOG_ERROR("%s", err);
}

uint64_t kaccesos_version(void) {
    struct stat st = { 0 };   // sin inodo: no es el de antes y se vuelve a leer
    time_t ahora = time(NULL);
    bool hay = lstat(D.op.rutas.acceso, &st) == 0;
    if (!hay && errno != ENOENT) hay = true;   // está, pero no se puede mirar: que falle al leerlo
    // Si no se pudo leer, otra vez cada segundo: pudo ser un fallo pasajero.
    bool otra_vez = A.leido && !A.vale && ahora != A.intento;
    bool mismo = A.leido && hay == A.hay && (!hay || (st.st_ino == A.ino && st.st_mtim.tv_sec == A.mtime.tv_sec &&
                                             st.st_mtim.tv_nsec == A.mtime.tv_nsec));
    if (mismo && !otra_vez) return A.version;
    bool ya_dicho = mismo && !A.vale;
    A.intento = ahora;
    if (!A.leido) leer_anotado();
    char err[256] = "";
    KAcceso nuevo;
    A.vale = kacceso_abrir(D.op.rutas.acceso, &nuevo, err, sizeof err);   // si no, vacío: tampoco hay carpetas
    pthread_mutex_lock(&g_carpetas_mx);
    KAcceso viejo = A.acceso;
    A.acceso = nuevo;
    pthread_mutex_unlock(&g_carpetas_mx);
    kacceso_liberar(&viejo);
    A.leido = true;
    A.hay = hay;
    if (hay) {
        A.ino = st.st_ino;
        A.mtime = st.st_mtim;
    }
    A.version++;
    if (A.vale) apuntar_cambios();
    else if (!ya_dicho) LOG_ERROR("Remote connections are closed until this is fixed: %s", err);
    return A.version;
}

const char* kaccesos_aplicar(KTokenRemoto* t, char* err, size_t err_size) {
    kaccesos_version();
    if (!A.vale) {
        snprintf(err, err_size, "the access list of this computer cannot be read");
        return "access";
    }
    const KPersona* p = kacceso_persona(&A.acceso, t->nombre);
    if (!p) return NULL;   // los de su token
    if (!p->activa) {
        snprintf(err, err_size, "the access of \"%s\" is turned off", t->nombre);
        return "disabled";
    }
    if (kacceso_permisos(&A.acceso, p, t->permisos, &t->n_permisos)) return NULL;
    snprintf(err, err_size, "the access list of this computer cannot be read");
    return "access";
}

bool kaccesos_carpeta(const char* ruta, KCompartida* out) {
    pthread_mutex_lock(&g_carpetas_mx);
    const KCompartida* c = kacceso_carpeta(&A.acceso, ruta);
    if (c) *out = *c;
    pthread_mutex_unlock(&g_carpetas_mx);
    return c != NULL;
}

void kaccesos_equipo(char out[KACCESO_EQUIPO_MAX]) {
    kaccesos_version();
    kacceso_equipo(&A.acceso, out);
}

const char* kaccesos_terminal(void) { return A.vale ? A.acceso.terminal : ""; }

size_t kaccesos_carpetas(KCompartida out[KACCESO_CARPETAS_MAX]) {
    pthread_mutex_lock(&g_carpetas_mx);
    size_t n = A.acceso.n_carpetas;
    if (n) memcpy(out, A.acceso.carpetas, n * sizeof *out);
    pthread_mutex_unlock(&g_carpetas_mx);
    return n;
}

// Uno de remote/NOMBRE.json, con lo que puede.
static void persona_json(JsonBuf* b, const KTokenRemoto* t) {
    const KPersona* p = kacceso_persona(&A.acceso, t->nombre);
    KPermiso todos[KPERMISOS_MAX];
    size_t n = 0;
    if (p) kacceso_permisos(&A.acceso, p, todos, &n);
    json_buf_puts(b, "{\"name\":");
    json_put_string(b, t->nombre);
    json_buf_printf(b, ",\"enabled\":%s,\"expires\":%lld,\"serial\":%lld,\"created\":", !p || p->activa ? "true" : "false",
                    (long long)t->caduca, (long long)t->serie);
    json_put_string(b, t->creado);
    json_buf_puts(b, ",\"by\":");
    json_put_string(b, t->por);
    json_buf_puts(b, ",\"groups\":[");
    for (size_t i = 0; p && i < p->n_grupos; i++) {
        if (i) json_buf_puts(b, ",");
        json_put_string(b, p->grupos[i]);
    }
    json_buf_puts(b, "],\"own\":");
    kpermisos_json(b, p ? p->permisos.lista : t->permisos, p ? p->permisos.n : t->n_permisos);
    json_buf_puts(b, ",\"permissions\":");
    kpermisos_json(b, p ? todos : t->permisos, p ? n : t->n_permisos);
    json_buf_puts(b, "}");
}

void kaccesos_json(JsonBuf* b, bool cambios) {
    kaccesos_version();
    const KAcceso* a = &A.acceso;
    json_buf_printf(b, "{\"serial\":%lld,\"changes\":%s,\"new_users\":%s,\"groups\":[", (long long)a->serie,
                    cambios && a->admin_remoto ? "true" : "false", cambios && a->admin_remoto && a->usuarios_remotos ? "true" : "false");
    for (size_t i = 0; i < a->n_grupos; i++) {
        json_buf_puts(b, i ? ",{\"name\":" : "{\"name\":");
        json_put_string(b, a->grupos[i].nombre);
        json_buf_puts(b, ",\"permissions\":");
        kpermisos_json(b, a->grupos[i].permisos.lista, a->grupos[i].permisos.n);
        json_buf_puts(b, "}");
    }
    json_buf_puts(b, "],\"shares\":[");
    for (size_t i = 0; i < a->n_carpetas; i++) {
        json_buf_puts(b, i ? ",{\"folder\":" : "{\"folder\":");
        json_put_string(b, a->carpetas[i].carpeta);
        json_buf_printf(b, ",\"write\":%s,\"hidden\":%s}", a->carpetas[i].escribir ? "true" : "false",
                        a->carpetas[i].ocultos ? "true" : "false");
    }
    json_buf_puts(b, "],\"people\":[");
    struct dirent** lista = NULL;
    int n = scandir(D.op.rutas.remoto, &lista, NULL, alphasort);
    bool primera = true;
    for (int i = 0; i < n; i++) {
        size_t largo = strlen(lista[i]->d_name), len = 0;
        char ruta[PATH_MAX + 300];
        snprintf(ruta, sizeof ruta, "%s/%s", D.op.rutas.remoto, lista[i]->d_name);
        char* texto = largo > 5 && strcmp(lista[i]->d_name + largo - 5, ".json") == 0
                          ? kleer_archivo(ruta, KTOKEN_REMOTO_TEXTO_MAX, &len, NULL, 0) : NULL;
        KTokenRemoto t;
        if (texto && ktoken_remoto_cuerpo_leer(texto, len, &t, NULL, 0)) {
            if (!primera) json_buf_puts(b, ",");
            primera = false;
            persona_json(b, &t);
        }
        free(texto);
        free(lista[i]);
    }
    free(lista);
    json_buf_puts(b, "]}");
}

void kaccesos_cuentas_json(JsonBuf* b) {
    kaccesos_version();
    kcuentas_json(&D.op.rutas, &A.acceso, b);
}

void kaccesos_soltar(void) {
    pthread_mutex_lock(&g_carpetas_mx);
    kacceso_liberar(&A.acceso);
    memset(&A, 0, sizeof A);
    pthread_mutex_unlock(&g_carpetas_mx);
}
