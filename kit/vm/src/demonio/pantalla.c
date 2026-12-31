// Una app en la pantalla de este equipo, que no tiene escritorio: la pide un módulo con daemon.screen y la lanza
// `kintsugi-installer screen` (instalador_pantalla.c), que arranca antes de bajar de usuario y solo si está encendido
// en access.json. Los módulos llaman desde sus hilos y esperan; las respuestas las lee el hilo principal.
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/acceso.h"
#include "logging.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define ESPERA_S 4   // una llamada a un módulo tiene 5; quitar una app, 2 como mucho
#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

static struct {
    pthread_mutex_t mx;           // todo menos ayudante
    pthread_cond_t  cambio;
    pid_t           ayudante;
    int             fd;
    bool            esperando;    // alguien espera respuesta
    char            respuesta;    // la suya; 0: aún no
    char            motivo[400];
    char            pedida[KNOMBRE_MAX + 1];
    char            app[KNOMBRE_MAX + 1];      // la que hay; "": ninguna
    pid_t           pid;
    uint64_t        inicio;
    char            ultima[KNOMBRE_MAX + 1];   // la que acabó mal, y lo que dijo
    char            fallo[400];
} P = { .mx = PTHREAD_MUTEX_INITIALIZER, .cambio = PTHREAD_COND_INITIALIZER, .fd = -1 };

void kpantalla_iniciar(void) {
    KAcceso a;
    const KRutas* r = &D.op.rutas;
    bool encendida = kacceso_abrir(r->acceso, &a, NULL, 0) && a.pantalla;
    kacceso_liberar(&a);
    if (encendida) P.fd = kayudante_lanzar("screen", D.op.usuario ? D.op.usuario : "", &P.ayudante);
}

int kpantalla_fd(void) { return P.fd; }   // solo lo cambia el hilo principal

void kpantalla_cerrar(void) {
    pthread_mutex_lock(&P.mx);
    int fd = P.fd;
    P.fd = -1;
    P.app[0] = '\0';
    pthread_mutex_unlock(&P.mx);
    if (fd < 0) return;
    close(fd);
    while (waitpid(P.ayudante, NULL, 0) < 0 && errno == EINTR) {}
}

// Lo último que dijo una app, en una línea.
static void una_linea(const char* texto, char* out, size_t size) {
    size_t n = 0;
    while (*texto == '\n' || *texto == ' ') texto++;
    for (; *texto && n + 1 < size; texto++) {
        char c = *texto;
        if (c == '\n') c = ' ';
        if ((unsigned char)c < 0x20 || c == 0x7f || (c == ' ' && n && out[n - 1] == ' ')) continue;
        out[n++] = c;
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

void kpantalla_leer(void) {
    char texto[512];
    ssize_t n = recv(P.fd, texto, sizeof texto - 1, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
        LOG_ERROR("The helper for the apps on the screen ended");
        kpantalla_cerrar();
        texto[0] = 'E';
        n = 1;
    }
    texto[n] = '\0';
    pthread_mutex_lock(&P.mx);
    if (texto[0] == 'X') {
        char* dijo = strchr(texto, ' ');
        int codigo = atoi(texto + 1);
        snprintf(P.ultima, sizeof P.ultima, "%s", P.app);
        una_linea(dijo ? dijo : "", P.fallo, sizeof P.fallo);
        if (!codigo) P.fallo[0] = '\0';
        else if (!P.fallo[0]) snprintf(P.fallo, sizeof P.fallo, "it ended with the code %d", codigo);
        if (codigo) LOG_WARN("The app %s left the screen: %s", P.app, P.fallo);
        else LOG_INFO("The app %s left the screen", P.app);
        P.app[0] = '\0';
    } else {
        P.respuesta = texto[0];
        snprintf(P.motivo, sizeof P.motivo, "%.*s", (int)sizeof P.motivo - 1, texto[1] ? texto + 1 : "it could not be done");
        if (texto[0] == 'S') {
            snprintf(P.app, sizeof P.app, "%s", P.pedida);
            P.pid = (pid_t)atoi(texto + 1);
            P.inicio = kproceso_inicio(P.pid);
            P.ultima[0] = '\0';
        } else if (texto[0] == 'K') {
            P.app[0] = P.ultima[0] = '\0';
        }
        pthread_cond_broadcast(&P.cambio);
    }
    pthread_mutex_unlock(&P.mx);
}

bool kpantalla_es(pid_t pid, uint64_t inicio, const char* app) {
    pthread_mutex_lock(&P.mx);
    bool es = P.app[0] && P.pid == pid && P.inicio == inicio && strcmp(P.app, app) == 0;
    pthread_mutex_unlock(&P.mx);
    return es;
}

// Con el candado. Manda el encargo y espera lo que conteste.
static bool pedir(const char* orden, const char* app, char* err, size_t err_size) {
    char encargo[KNOMBRE_MAX + 16];
    size_t n = (size_t)snprintf(encargo, sizeof encargo, "%s%c%s", orden, '\0', app) + 1;
    snprintf(P.pedida, sizeof P.pedida, "%s", app);
    P.respuesta = 0;
    P.esperando = true;
    bool ok = send(P.fd, encargo, n, MSG_NOSIGNAL) == (ssize_t)n;
    struct timespec hasta;
    clock_gettime(CLOCK_REALTIME, &hasta);
    hasta.tv_sec += ESPERA_S;
    while (ok && !P.respuesta) ok = pthread_cond_timedwait(&P.cambio, &P.mx, &hasta) == 0;
    P.esperando = false;
    if (P.respuesta == 'S' || P.respuesta == 'K') return true;
    ERR("%s", P.respuesta ? P.motivo : "the screen did not answer in time");
    return false;
}

// Por qué no hay ayudante: apagado, o encendido después de arrancar.
static const char* sin_ayudante(void) {
    KAcceso a;
    bool encendida = kacceso_abrir(D.op.rutas.acceso, &a, NULL, 0) && a.pantalla;
    kacceso_liberar(&a);
    return encendida ? "apps on the screen of this computer were allowed after its daemon started: restart the daemon there"
                     : "this computer does not show apps on its screen. On it, run: kintsugictl access screen on, and restart the daemon";
}

bool kpantalla_cambiar(bool mostrar, const char* app, char* err, size_t err_size) {
    pthread_mutex_lock(&P.mx);
    bool suya = strcmp(P.app, app) == 0, ok = false;
    if (P.fd < 0) ERR("%s", sin_ayudante());
    else if (P.esperando) ERR("the screen is changing: try again");
    else if (suya == mostrar) ok = true;   // ya está así
    else if (mostrar && P.app[0]) ERR("%s is already on the screen", P.app);
    else ok = pedir(mostrar ? "show" : "clear", mostrar ? app : "", err, err_size);
    pthread_mutex_unlock(&P.mx);
    return ok;
}

void kpantalla_json(const char* app, JsonBuf* b) {
    pthread_mutex_lock(&P.mx);
    bool suya = strcmp(P.app, app) == 0;
    json_buf_printf(b, "{\"enabled\":%s,\"showing\":%s,\"busy\":%s,\"error\":", P.fd >= 0 ? "true" : "false",
                    suya ? "true" : "false", P.app[0] && !suya ? "true" : "false");
    if (P.ultima[0] && P.fallo[0] && strcmp(P.ultima, app) == 0) json_put_string(b, P.fallo);
    else json_buf_puts(b, "null");
    json_buf_puts(b, "}");
    pthread_mutex_unlock(&P.mx);
}
