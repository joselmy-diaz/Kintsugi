// Una terminal de este equipo para otro (`terminal open`): la abre `kintsugi-installer terminal`
// (instalador_terminales.c), que arranca antes de bajar de usuario y solo si está encendido en access.json. El demonio
// pasa lo que se escribe y lo que sale, y no guarda nada de ello. Una por conexión, y acaba con ella. Todo, del hilo principal.
//
//   terminal open COLUMNS ROWS   -> {"ok":true,"user":"ana"}, y desde ahí, sin pedirlo, {"ok":true,"data":BASE64}
//                                   y al final {"ok":true,"exit":CODE}
//   terminal write BASE64        sin respuesta, salvo un error
//   terminal resize COLUMNS ROWS sin respuesta, salvo un error
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/acceso.h"
#include "logging.h"
#include "utils/base64.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define TROZO (16u * 1024)
#define SALIDA_LLENA (64u * 1024)        // con esto por mandar no se lee más de la terminal: el programa espera
#define FINAL_MAX (1024u * 1024)         // lo que se lee como mucho cuando la shell ya acabó
#define PENDIENTE_MAX (1024u * 1024)     // lo escrito que el programa aún no ha leído

struct KTerminalD {
    int    fd;
    pid_t  pid;
    char   cuenta[KACCESO_CUENTA_MAX];
    bool   colgada;                      // ya no queda nada que leer: falta su código
    char*  pendiente;
    size_t n;
};

static struct {
    int   fd;
    pid_t ayudante;
} T = { .fd = -1 };

void kterminales_iniciar(void) {
    KAcceso a;
    bool encendidas = kacceso_abrir(D.op.rutas.acceso, &a, NULL, 0) && a.terminal[0];
    kacceso_liberar(&a);
    if (encendidas) T.fd = kayudante_lanzar("terminal", D.op.usuario ? D.op.usuario : "", &T.ayudante);
}

int kterminales_fd(void) { return T.fd; }

void kterminales_cerrar(void) {
    if (T.fd < 0) return;
    close(T.fd);
    T.fd = -1;
    while (waitpid(T.ayudante, NULL, 0) < 0 && errno == EINTR) {}
}

void kterminal_soltar(KConexionD* c) {
    KTerminalD* t = c->terminal;
    if (!t) return;
    c->terminal = NULL;
    close(t->fd);   // la shell recibe SIGHUP
    LOG_INFO("The terminal of \"%s\" (%s, PID %d) was closed", c->remoto.nombre, t->cuenta, (int)t->pid);
    if (t->pendiente) explicit_bzero(t->pendiente, t->n);
    free(t->pendiente);
    free(t);
}

bool kterminal_permitida(const KConexionD* c) {
    return !c->terminal || (kconexion_puede(c, KPERMISO_TERMINAL, "") && strcmp(kaccesos_terminal(), c->terminal->cuenta) == 0);
}

// ---------------------------------------------------------------- lo que sale y lo que entra

static void leer(KConexionD* c, size_t llena) {
    KTerminalD* t = c->terminal;
    char datos[TROZO];
    while (!t->colgada && !c->cerrar && c->salida_len < llena) {
        ssize_t n = read(t->fd, datos, sizeof datos);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        if (n <= 0) {   // EIO: nadie la tiene abierta por dentro
            t->colgada = true;
            break;
        }
        char* texto = base64_encode(datos, (size_t)n);
        JsonBuf b;
        krespuesta_abrir(&b);
        json_buf_puts(&b, ",\"data\":\"");
        json_buf_puts(&b, texto ? texto : "");
        json_buf_puts(&b, "\"");
        krespuesta_enviar(c, &b);
        free(texto);
    }
    explicit_bzero(datos, sizeof datos);
}

static void escribir(KTerminalD* t) {
    size_t hecho = 0;
    while (hecho < t->n) {
        ssize_t n = write(t->fd, t->pendiente + hecho, t->n - hecho);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        if (n <= 0) hecho = t->n;   // ya no hay quien lo lea
        else hecho += (size_t)n;
    }
    if (!hecho) return;
    size_t queda = t->n - hecho;
    memmove(t->pendiente, t->pendiente + hecho, queda);
    explicit_bzero(t->pendiente + queda, hecho);   // pudo ser una contraseña
    t->n = queda;
}

struct pollfd kterminal_poll(const KConexionD* c) {
    const KTerminalD* t = c->terminal;
    short que = 0;
    if (t && !t->colgada && !c->cerrar && c->salida_len < SALIDA_LLENA) que |= POLLIN;
    if (t && !t->colgada && t->n) que |= POLLOUT;
    // Sin nada que mirar, -1: colgada, poll volvería sin parar.
    return (struct pollfd){ que ? t->fd : -1, que, 0 };
}

void kterminal_evento(int fd) {
    for (size_t i = 0; i < D.n_conexiones; i++) {
        KConexionD* c = D.conexiones[i];
        if (!c->terminal || c->terminal->fd != fd) continue;
        escribir(c->terminal);
        leer(c, SALIDA_LLENA);
        return;
    }
}

// ---------------------------------------------------------------- el ayudante

static KConexionD* quien_la_pidio(uint64_t id) {
    for (size_t i = 0; i < D.n_conexiones; i++)
        if (D.conexiones[i]->id == id && D.conexiones[i]->esperando_ayudante) return D.conexiones[i];
    return NULL;
}

static void no_se_abrio(KConexionD* c, const char* motivo) {
    c->esperando_ayudante = false;
    kconexion_auditar(c, "terminal.open", "", false, motivo);
    kresponder_error(c, "terminal", "%s", motivo);
    kprotocolo_atender(c);
}

static void abierta(KConexionD* c, int fd, pid_t pid, const char* cuenta) {
    KTerminalD* t = calloc(1, sizeof *t);
    if (!t) {
        close(fd);
        no_se_abrio(c, "out of memory");
        return;
    }
    fcntl(fd, F_SETFL, O_NONBLOCK);
    t->fd = fd;
    t->pid = pid;
    snprintf(t->cuenta, sizeof t->cuenta, "%s", cuenta);
    c->terminal = t;
    c->esperando_ayudante = false;
    LOG_INFO("Terminal of \"%s\" as %s (PID %d)", c->remoto.nombre, cuenta, (int)pid);
    kconexion_auditar(c, "terminal.open", cuenta, true, "");
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"user\":");
    json_put_string(&b, cuenta);
    krespuesta_enviar(c, &b);
    kprotocolo_atender(c);
}

static void acabada(pid_t pid, int codigo) {
    for (size_t i = 0; i < D.n_conexiones; i++) {
        KConexionD* c = D.conexiones[i];
        if (!c->terminal || c->terminal->pid != pid) continue;
        leer(c, c->salida_len + FINAL_MAX);   // lo último que escribió
        JsonBuf b;
        krespuesta_abrir(&b);
        json_buf_printf(&b, ",\"exit\":%d", codigo);
        krespuesta_enviar(c, &b);
        kterminal_soltar(c);
        c->cerrar = true;
        return;
    }
}

void kterminales_leer(void) {
    char texto[512];
    union {
        struct cmsghdr cabecera;
        char           sitio[CMSG_SPACE(sizeof(int))];
    } u;
    struct iovec v = { texto, sizeof texto - 1 };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.sitio, .msg_controllen = sizeof u.sitio };
    ssize_t n = recvmsg(T.fd, &m, MSG_CMSG_CLOEXEC);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
        LOG_ERROR("The helper for the terminals of other computers ended");
        kterminales_cerrar();
        // Las abiertas siguen, pero nadie diría cuándo acaban.
        for (size_t i = 0; i < D.n_conexiones; i++) {
            KConexionD* c = D.conexiones[i];
            if (c->terminal || c->abriendo_terminal) {
                kresponder_error(c, "terminal", "terminals from other computers stopped working there");
                kterminal_soltar(c);
                c->cerrar = true;
            }
        }
        return;
    }
    texto[n] = '\0';
    int fd = -1;
    struct cmsghdr* h = CMSG_FIRSTHDR(&m);
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(h), sizeof fd);
    char* resto = strchr(texto, ' ');
    resto = resto ? resto + 1 : texto + n;
    if (texto[0] == 'X') {
        acabada((pid_t)atoi(texto + 1), atoi(resto));
    } else {
        KConexionD* c = quien_la_pidio(strtoull(texto + 1, NULL, 10));
        if (c) c->abriendo_terminal = false;
        char* cuenta = strchr(resto, ' ');
        if (c && texto[0] == 'S' && fd >= 0 && cuenta) {
            abierta(c, fd, (pid_t)atoi(resto), cuenta + 1);
            fd = -1;
        } else if (c) {
            no_se_abrio(c, texto[0] == 'E' ? resto : "it could not be done");
        }
    }
    if (fd >= 0) close(fd);   // quien la pidió ya no está
}

// ---------------------------------------------------------------- la orden

static bool medidas(const KPeticion* p, int* cols, int* filas) {
    if (p->argc != 4) return false;
    *cols = atoi(p->argv[2]);
    *filas = atoi(p->argv[3]);
    return *cols >= KTERMINAL_MIN && *cols <= KTERMINAL_COLUMNAS_MAX && *filas >= KTERMINAL_MIN && *filas <= KTERMINAL_FILAS_MAX;
}

static void pedir(KConexionD* c, int cols, int filas) {
    if (c->terminal) {
        kresponder_error(c, "usage", "this connection already has a terminal");
        return;
    }
    if (T.fd < 0) {
        const char* motivo = kaccesos_terminal()[0]
            ? "terminals were allowed on that computer after its daemon started: restart the daemon there"
            : "that computer does not open terminals for others. On it, run: kintsugictl access terminal on, and restart the daemon";
        kconexion_auditar(c, "terminal.open", "", false, "off");
        kresponder_error(c, "terminal_off", "%s", motivo);
        return;
    }
    char medida[64];
    int n = snprintf(medida, sizeof medida, "%llu%c%d%c%d", (unsigned long long)c->id, '\0', cols, '\0', filas) + 1;
    size_t largo = strlen(c->remoto_token) + 1;
    struct iovec v[2] = { { c->remoto_token, largo }, { medida, (size_t)n } };
    struct msghdr m = { .msg_iov = v, .msg_iovlen = 2 };
    if (sendmsg(T.fd, &m, MSG_NOSIGNAL) != (ssize_t)(largo + (size_t)n)) {
        kresponder_error(c, "busy", "too many terminals are being opened: try again");
        return;
    }
    c->esperando_ayudante = c->abriendo_terminal = true;
}

static void anadir(KConexionD* c, const char* base64) {
    KTerminalD* t = c->terminal;
    size_t largo = 0;
    char* datos = base64_decode(base64, &largo);
    char* todo = datos && t->n + largo <= PENDIENTE_MAX ? malloc(t->n + largo + 1) : NULL;
    if (!datos) {
        kresponder_error(c, "usage", "usage: terminal write BASE64");
    } else if (!todo) {
        kresponder_error(c, "limit", "the program in the terminal is not reading what is written");
    } else {
        if (t->n) memcpy(todo, t->pendiente, t->n);
        memcpy(todo + t->n, datos, largo);
        if (t->pendiente) explicit_bzero(t->pendiente, t->n);
        free(t->pendiente);
        t->pendiente = todo;
        t->n += largo;
        if (!t->colgada) escribir(t);
    }
    if (datos) explicit_bzero(datos, largo);
    free(datos);
}

void korden_terminal(KConexionD* c, const KPeticion* p) {
    const char* que = p->argc > 1 ? p->argv[1] : "";
    int cols, filas;
    if (!c->remota) {
        kresponder_error(c, "usage", "only for connections from other computers");
    } else if (!strcmp(que, "open") && medidas(p, &cols, &filas)) {
        pedir(c, cols, filas);
    } else if (!c->terminal && (!strcmp(que, "write") || !strcmp(que, "resize"))) {
        kresponder_error(c, "usage", "this connection has no terminal: terminal open COLUMNS ROWS");
    } else if (!strcmp(que, "write") && p->argc == 3) {
        anadir(c, p->argv[2]);
    } else if (!strcmp(que, "resize") && medidas(p, &cols, &filas)) {
        struct winsize t = { .ws_row = (unsigned short)filas, .ws_col = (unsigned short)cols };
        ioctl(c->terminal->fd, TIOCSWINSZ, &t);
    } else {
        kresponder_error(c, "usage", "usage: terminal open COLUMNS ROWS | write BASE64 | resize COLUMNS ROWS");
    }
}
