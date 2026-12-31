#include "demonio/cliente.h"
#include "demonio/rutas.h"
#include "utils/json.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)
#define MOTIVO(m) do { if (motivo) *motivo = (m); } while (0)

static long long ahora_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

const char* kcliente_motivo_texto(KCliError motivo) {
    switch (motivo) {
        case KCLI_NO_HAY: return "The daemon is not running. Start it with: sudo dinitctl start kintsugi";
        case KCLI_SIN_PERMISO: return "You have no permission to open the daemon socket";
        case KCLI_TIEMPO: return "The daemon is not responding";
        default: return "Could not talk to the daemon";
    }
}

KConexion* kcliente_conectar(const char* ruta, int timeout_ms, KCliError* motivo,
                             char* err, size_t err_size) {
    MOTIVO(KCLI_OK);
    if (!ruta) ruta = krutas_socket_cliente();
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(ruta) >= sizeof addr.sun_path) {
        ERR("socket path too long: %s", ruta);
        MOTIVO(KCLI_ERROR);
        return NULL;
    }
    strcpy(addr.sun_path, ruta);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        ERR("socket: %s", strerror(errno));
        MOTIVO(KCLI_ERROR);
        return NULL;
    }
    if (connect(fd, (struct sockaddr*)&addr, sizeof addr) != 0) {
        int e = errno;
        if (e == EINPROGRESS || e == EAGAIN) {
            struct pollfd p = { fd, POLLOUT, 0 };
            int soerr = 0;
            socklen_t sl = sizeof soerr;
            if (poll(&p, 1, timeout_ms) <= 0) {
                ERR("%s: the daemon is not responding", ruta);
                MOTIVO(KCLI_TIEMPO);
                close(fd);
                return NULL;
            }
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl);
            e = soerr;
        }
        if (e != 0) {
            ERR("%s: %s", ruta, strerror(e));
            MOTIVO(e == EACCES || e == EPERM ? KCLI_SIN_PERMISO :
                   (e == ENOENT || e == ECONNREFUSED) ? KCLI_NO_HAY : KCLI_ERROR);
            close(fd);
            return NULL;
        }
    }
    KConexion* c = calloc(1, sizeof *c);
    if (!c) {
        close(fd);
        MOTIVO(KCLI_ERROR);
        return NULL;
    }
    c->fd = fd;
    return c;
}

void kcliente_cerrar(KConexion* c) {
    if (!c) return;
    close(c->fd);
    free(c->buf);
    free(c);
}

// Una orden es una línea: con un salto de línea dentro, lo que va detrás
// (una clave o un nombre que da un script, p. ej. daemon.read("x\nrun app"))
// llegaría al demonio como otra orden.
static bool linea_valida(const char* linea) {
    return !strpbrk(linea, "\r\n");
}

bool kcliente_enviar(KConexion* c, const char* linea) {
    if (!linea_valida(linea)) return false;
    size_t len = strlen(linea);
    char* data = malloc(len + 1);
    if (!data) return false;
    memcpy(data, linea, len);
    data[len] = '\n';
    size_t enviado = 0;
    bool ok = true;
    while (enviado < len + 1) {
        ssize_t n = send(c->fd, data + enviado, len + 1 - enviado, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p = { c->fd, POLLOUT, 0 };
            if (poll(&p, 1, 5000) <= 0) { ok = false; break; }
            continue;
        }
        if (n <= 0) { ok = false; break; }
        enviado += (size_t)n;
    }
    free(data);
    return ok;
}

char* kcliente_linea(KConexion* c, int timeout_ms, KCliError* motivo) {
    MOTIVO(KCLI_OK);
    long long limite = timeout_ms >= 0 ? ahora_ms() + timeout_ms : -1;
    for (;;) {
        char* nl = c->len ? memchr(c->buf, '\n', c->len) : NULL;
        if (nl) {
            size_t n = (size_t)(nl - c->buf);
            char* linea = malloc(n + 1);
            if (!linea) return NULL;
            memcpy(linea, c->buf, n);
            linea[n] = '\0';
            memmove(c->buf, nl + 1, c->len - n - 1);
            c->len -= n + 1;
            return linea;
        }
        if (c->len >= KLINEA_MAX) {
            MOTIVO(KCLI_ERROR);
            return NULL;
        }
        int espera = -1;
        if (limite >= 0) {
            long long resta = limite - ahora_ms();
            if (resta <= 0) {
                MOTIVO(KCLI_TIEMPO);
                return NULL;
            }
            espera = (int)resta;
        }
        struct pollfd p = { c->fd, POLLIN, 0 };
        int r = poll(&p, 1, espera);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) {
            MOTIVO(KCLI_TIEMPO);
            return NULL;
        }
        if (r < 0) {
            MOTIVO(KCLI_ERROR);
            return NULL;
        }
        if (c->cap - c->len < 4096) {
            size_t cap = c->cap ? c->cap * 2 : 8192;
            char* buf = realloc(c->buf, cap);
            if (!buf) return NULL;
            c->buf = buf;
            c->cap = cap;
        }
        ssize_t n = recv(c->fd, c->buf + c->len, c->cap - c->len, 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) {
            MOTIVO(KCLI_NO_HAY);
            return NULL;
        }
        c->len += (size_t)n;
    }
}

KValue kcliente_pedir(KConexion* c, const char* linea, int timeout_ms, KCliError* motivo,
                      char* err, size_t err_size) {
    MOTIVO(KCLI_OK);
    if (!linea_valida(linea)) {
        ERR("invalid request: a key or name has a line break");
        MOTIVO(KCLI_ERROR);
        return KV_NULL;
    }
    if (!kcliente_enviar(c, linea)) {
        ERR("could not send the request to the daemon");
        MOTIVO(KCLI_NO_HAY);
        return KV_NULL;
    }
    // El demonio contesta en orden: antes van las de las peticiones que se
    // dejaron de esperar, que son de otra cosa.
    KCliError m;
    long long limite = ahora_ms() + timeout_ms;
    char* respuesta;
    for (;;) {
        long long resta = limite - ahora_ms();
        respuesta = kcliente_linea(c, timeout_ms < 0 ? -1 : resta > 0 ? (int)resta : 0, &m);
        if (!respuesta || c->late == 0) break;
        c->late--;
        free(respuesta);
    }
    if (!respuesta) {
        if (m == KCLI_TIEMPO) c->late++;
        MOTIVO(m);
        ERR("%s", m == KCLI_TIEMPO ? "the daemon did not answer in time" : "the daemon closed the connection");
        return KV_NULL;
    }
    KValue obj;
    char perr[96];
    if (!json_parse(respuesta, strlen(respuesta), &obj, perr, sizeof perr) || !dc_is_dict(obj)) {
        ERR("invalid answer from the daemon: %s", perr);
        MOTIVO(KCLI_ERROR);
        dc_release(obj);
        free(respuesta);
        return KV_NULL;
    }
    free(respuesta);
    int64_t version = 0;
    if (json_get_int(obj, "version", &version) && version != KPROTOCOLO_VERSION) {
        ERR("The daemon uses protocol version %lld and the client %d; restart the daemon",
            (long long)version, KPROTOCOLO_VERSION);
        MOTIVO(KCLI_ERROR);
        dc_release(obj);
        return KV_NULL;
    }
    return obj;
}

// ============================================================================
// Sesión del proceso
// ============================================================================

static pthread_mutex_t g_sesion_lock = PTHREAD_MUTEX_INITIALIZER;
static KConexion* g_sesion = NULL;
static bool g_sesion_fallida = false;   // se intentó abrir y el demonio no estaba

bool kcliente_sesion_abrir(KCliError* motivo, char* err, size_t err_size) {
    pthread_mutex_lock(&g_sesion_lock);
    if (!g_sesion) g_sesion = kcliente_conectar(NULL, 2000, motivo, err, err_size);
    bool ok = g_sesion != NULL;
    g_sesion_fallida = !ok;
    pthread_mutex_unlock(&g_sesion_lock);
    return ok;
}

bool kcliente_sesion_fallida(void) {
    pthread_mutex_lock(&g_sesion_lock);
    bool fallida = g_sesion_fallida;
    pthread_mutex_unlock(&g_sesion_lock);
    return fallida;
}

bool kcliente_sesion_activa(void) {
    pthread_mutex_lock(&g_sesion_lock);
    bool ok = g_sesion != NULL;
    pthread_mutex_unlock(&g_sesion_lock);
    return ok;
}

KValue kcliente_sesion_pedir(const char* linea, int timeout_ms, char* err, size_t err_size) {
    pthread_mutex_lock(&g_sesion_lock);
    KValue r = KV_NULL;
    if (!g_sesion) {
        ERR("%s", "this script has no connection to the daemon (missing !# permission?)");
    } else {
        KCliError motivo;
        r = kcliente_pedir(g_sesion, linea, timeout_ms, &motivo, err, err_size);
        if (kv_is_null(r) && motivo == KCLI_NO_HAY) {
            kcliente_cerrar(g_sesion);
            g_sesion = NULL;
        }
    }
    pthread_mutex_unlock(&g_sesion_lock);
    return r;
}

void kcliente_sesion_cerrar(void) {
    pthread_mutex_lock(&g_sesion_lock);
    kcliente_cerrar(g_sesion);
    g_sesion = NULL;
    pthread_mutex_unlock(&g_sesion_lock);
}
