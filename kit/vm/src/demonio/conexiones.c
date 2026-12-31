// El socket del demonio y sus conexiones: aceptar, leer, revisar y cerrar.
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/cliente.h"
#include "logging.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define CONEXIONES_POR_USUARIO 16
// Las de todos los equipos juntos; las de cada uno, en remotas.c.
#define CONEXIONES_PASARELA 256
// Lo que espera a quien no lee para cerrarle. Más si es él quien terminó de mandar y aún
// le llega una respuesta grande.
#define CERRAR_MS 5000
#define CERRAR_FIN_MS 30000
#define ACEPTAR_PAUSA_MS 100

bool kprotocolo_iniciar(void) {
    const char* ruta = D.op.rutas.socket;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(ruta) >= sizeof addr.sun_path) {
        LOG_ERROR("Socket path too long: %s", ruta);
        return false;
    }
    strcpy(addr.sun_path, ruta);
    // Si otro demonio ya escucha ahí, no se le quita el socket.
    KConexion* otro = kcliente_conectar(ruta, 500, NULL, NULL, 0);
    if (otro) {
        kcliente_cerrar(otro);
        LOG_ERROR("Another daemon is already listening on %s", ruta);
        return false;
    }
    unlink(ruta);
    D.srv_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (D.srv_fd < 0 || bind(D.srv_fd, (struct sockaddr*)&addr, sizeof addr) != 0 ||
        chmod(ruta, 0666) != 0 || listen(D.srv_fd, 64) != 0) {
        LOG_ERROR("Could not open the socket %s: %s", ruta, strerror(errno));
        if (D.srv_fd >= 0) close(D.srv_fd);
        D.srv_fd = -1;
        return false;
    }
    LOG_INFO("Listening on %s", ruta);
    return true;
}

static long long g_aceptar_desde;

int kprotocolo_escucha(void) { return kahora_ms() >= g_aceptar_desde ? D.srv_fd : -1; }

void kprotocolo_aceptar(void) {
    for (;;) {
        int fd = accept4(D.srv_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            // Sin descriptores o sin memoria la conexión sigue en la cola: poll volvería sin parar.
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)
                g_aceptar_desde = kahora_ms() + ACEPTAR_PAUSA_MS;
            return;
        }
        struct ucred cred;
        socklen_t len = sizeof cred;
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
            close(fd);
            continue;
        }
        // PID 0: el proceso está en otro espacio de PIDs (un contenedor con el
        // socket montado). Sin un PID propio no se le pueden atar permisos ni
        // un espacio tmp.PID: todos esos procesos compartirían los mismos.
        if (cred.pid <= 0 && cred.uid != 0) {
            char msg[200];
            int n = snprintf(msg, sizeof msg,
                             "{\"version\":%d,\"ok\":false,\"code\":\"denied\",\"error\":\"the daemon cannot see this "
                             "process (another PID namespace?)\"}\n", KPROTOCOLO_VERSION);
            (void)!send(fd, msg, (size_t)n, MSG_NOSIGNAL);
            close(fd);
            continue;
        }
        size_t del_usuario = 0;
        for (size_t i = 0; i < D.n_conexiones; i++)
            if (D.conexiones[i]->uid == cred.uid) del_usuario++;
        size_t tope = D.op.pasarela_uid >= 0 && (long)cred.uid == D.op.pasarela_uid ? CONEXIONES_PASARELA
                                                                                     : CONEXIONES_POR_USUARIO;
        if (cred.uid != 0 && del_usuario >= tope) {
            char msg[160];
            int n = snprintf(msg, sizeof msg,
                             "{\"version\":%d,\"ok\":false,\"code\":\"limit\",\"error\":\"too many connections (at most %zu)\"}\n",
                             KPROTOCOLO_VERSION, tope);
            (void)!send(fd, msg, (size_t)n, MSG_NOSIGNAL);
            close(fd);
            continue;
        }
        void* lista = realloc(D.conexiones, (D.n_conexiones + 1) * sizeof *D.conexiones);
        KConexionD* c = lista ? calloc(1, sizeof *c) : NULL;
        if (lista) D.conexiones = lista;
        if (!c) {
            close(fd);
            continue;
        }
        c->id = ++D.siguiente_id;
        c->fd = fd;
        c->pid = cred.pid;
        c->uid = cred.uid;
        c->inicio = kproceso_inicio(cred.pid);
        kproceso_script(cred.pid, c->script, sizeof c->script);
        D.conexiones[D.n_conexiones++] = c;
    }
}

void kprotocolo_leer(KConexionD* c) {
    for (;;) {
        if (c->entrada_cap - c->entrada_len < 4096) {
            if (c->entrada_cap >= KLINEA_MAX + 8192) {
                kresponder_error(c, "limit", "request too long");
                c->cerrar = true;
                return;
            }
            size_t cap = c->entrada_cap ? c->entrada_cap * 2 : 8192;
            char* e = realloc(c->entrada, cap);
            if (!e) return;
            c->entrada = e;
            c->entrada_cap = cap;
        }
        ssize_t n = recv(c->fd, c->entrada + c->entrada_len, c->entrada_cap - c->entrada_len - 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (n == 0) {
            // El cliente terminó de enviar: se atiende lo recibido y se
            // cierra después de responder.
            c->fin_entrada = true;
            break;
        }
        if (n < 0) {
            c->cerrar = true;
            c->salida_len = 0;
            return;
        }
        c->entrada_len += (size_t)n;
    }
    kprotocolo_atender(c);
}

static void cerrar_conexion(KConexionD* c) {
    for (size_t i = 0; i < D.n_conexiones; i++) {
        if (D.conexiones[i] == c) {
            D.conexiones[i] = D.conexiones[--D.n_conexiones];
            break;
        }
    }
    pid_t pid = c->pid;
    uint64_t inicio = c->inicio;
    if (c->remota) LOG_INFO("Remote connection \"%s\" ended", c->remoto.nombre);
    kterminal_soltar(c);
    kremota_caducar(c);
    free(c->remoto_cuerpo);
    if (c->remoto_token) explicit_bzero(c->remoto_token, strlen(c->remoto_token));
    free(c->remoto_token);
    close(c->fd);
    // Pudieron llevar un token o un código de emparejar.
    if (c->entrada) explicit_bzero(c->entrada, c->entrada_cap);
    if (c->salida) explicit_bzero(c->salida, c->salida_cap);
    free(c->entrada);
    free(c->salida);
    kpeticion_liberar(c->pendiente);
    free(c);
    kproceso_soltar(pid, inicio);
}

void kprotocolo_entregar_modulos(void) {
    KLlamada* ll;
    while ((ll = kmodulos_hechas_tomar())) {
        KConexionD* c = NULL;
        for (size_t i = 0; i < D.n_conexiones; i++)
            if (D.conexiones[i]->id == ll->conexion) c = D.conexiones[i];
        if (c) {
            c->esperando_modulo = false;
            if (c->pidiendo) kpeticion_contestar(c, ll);
            // Pudieron quitarle el acceso mientras esperaba (si es así, ya se le ha dicho).
            else if (!c->remota || kremota_vigente(c)) {
                if (kconexion_puede(c, "modules.use", ll->modulo) || !c->remota) kresponder_llamada(c, ll);
                else kresponder_error(c, "no_permission", "the remote token \"%s\" has no permission to use the module \"%s\"",
                                      c->remoto.nombre, ll->modulo);
            }
            kprotocolo_atender(c);
        }
        kllamada_soltar(ll);
    }
}

void kprotocolo_revisar(void) {
    long long ahora = kahora_ms();
    time_t segundo = time(NULL);
    kemparejar_revisar(false);
    // Aunque no haya nadie conectado: así los cambios se apuntan cuando se hacen.
    static time_t accesos_visto;
    if (accesos_visto != segundo) {
        accesos_visto = segundo;
        kaccesos_version();
        kemparejar_revisar_tokens();
        kauditoria_revisar();
    }
    for (size_t i = 0; i < D.n_conexiones; i++) {
        KConexionD* c = D.conexiones[i];
        // Un token remoto que caduca o se quita cierra también las conexiones
        // que esperan (wait) sin mandar nada (se mira una vez por segundo).
        if (c->remota && !c->cerrar && c->remoto_visto != segundo && !kremota_vigente(c)) continue;
        if (korden_wait_terminar(c, ahora)) kprotocolo_atender(c);
        korden_follow_seguir(c);
    }
    // Cerrar las que terminaron (de atrás hacia delante).
    for (size_t i = D.n_conexiones; i-- > 0;) {
        KConexionD* c = D.conexiones[i];
        if (!c->cerrar) continue;
        kterminal_soltar(c);   // aunque aún le quede algo por recibir
        if (!c->cerrar_ms) c->cerrar_ms = ahora + (c->fin_entrada ? CERRAR_FIN_MS : CERRAR_MS);
        if (c->salida_len == 0 || ahora >= c->cerrar_ms) cerrar_conexion(c);
    }
}

void kprotocolo_cerrar_todo(void) {
    while (D.n_conexiones > 0) cerrar_conexion(D.conexiones[D.n_conexiones - 1]);
    free(D.conexiones);
    D.conexiones = NULL;
    for (size_t i = 0; i < D.n_procesos; i++) free(D.procesos[i]);
    free(D.procesos);
    D.procesos = NULL;
    D.n_procesos = 0;
    if (D.srv_fd >= 0) {
        close(D.srv_fd);
        unlink(D.op.rutas.socket);
        D.srv_fd = -1;
    }
    kprotocolo_descartar_aut();
    kemparejar_revisar(true);
    kpeticiones_soltar();
    knombres_soltar();
}
