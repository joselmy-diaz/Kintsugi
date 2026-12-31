// kremoto_terminal: la terminal de otro equipo en la de este proceso (kintsugictl remote terminal). Una vez abierta,
// los dos lados mandan cuando quieren: aquí no hay pregunta y respuesta.
#define _GNU_SOURCE
#include "remoto_interno.h"
#include "utils/base64.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define TROZO (32u * 1024)      // en base64, y con la orden, cabe en un mensaje (64 KiB)
#define ENTRE_ENVIOS_MS 20      // la pasarela admite 100 mensajes por segundo: lo tecleado entre medias va junto
#define LATIDO_MS 20000
#define CALLADA_MS 50000        // ni a los latidos contesta: se perdió

static int g_aviso[2] = { -1, -1 };

static void al_cambiar(int s) {
    int antes = errno;
    (void)!write(g_aviso[1], s == SIGWINCH ? "w" : "q", 1);
    errno = antes;
}

static int64_t ahora_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int entre(int n, int min, int max, int si_no) { return n < min ? si_no : n > max ? max : n; }

static void medida(const char* orden, char* out, size_t size) {
    struct winsize t = { 0 };
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &t);
    snprintf(out, size, "terminal %s %d %d", orden, entre(t.ws_col, 2, 500, 80), entre(t.ws_row, 2, 300, 24));
}

static bool escribir(const char* datos, size_t n) {
    while (n > 0) {
        ssize_t k = write(STDOUT_FILENO, datos, n);
        if (k > 0) datos += k, n -= (size_t)k;
        else if (k < 0 && errno == EAGAIN) poll(&(struct pollfd){ STDOUT_FILENO, POLLOUT, 0 }, 1, 1000);
        else if (k < 0 && errno != EINTR) return false;
    }
    return true;
}

// Un mensaje del demonio. false: se acabó, con *codigo, o con el motivo en err.
static bool mensaje(char* json, int* codigo, char* err, size_t es) {
    if (!strstr(json, "\"ok\":true")) {
        kremoto_error_de(json, err, es);
        return false;
    }
    char* datos = strstr(json, "\"data\":\"");
    if (datos) {
        datos += strlen("\"data\":\"");
        datos[strcspn(datos, "\"")] = '\0';
        size_t n = 0;
        char* texto = base64_decode(datos, &n);
        bool ok = texto && escribir(texto, n);
        free(texto);
        if (!ok) snprintf(err, es, "could not write in this terminal");
        return ok;
    }
    const char* fin = strstr(json, "\"exit\":");
    if (!fin) return true;
    *codigo = atoi(fin + strlen("\"exit\":")) & 255;
    return false;
}

static bool recibir_todo(KRemoto* r, int* codigo, char* err, size_t es) {
    for (;;) {
        char* json = NULL;
        int hay = kremoto_siguiente(r, &json, err, es);
        if (hay <= 0) return hay == 0;
        bool sigue = mensaje(json, codigo, err, es);
        free(json);
        if (!sigue) return false;
    }
}

static bool mandar_escrito(KRemoto* r, const char* datos, size_t n, char* err, size_t es) {
    char* texto = base64_encode(datos, n);
    size_t largo = texto ? strlen(texto) + 32 : 0;
    char* linea = texto ? malloc(largo) : NULL;
    if (linea) snprintf(linea, largo, "terminal write %s", texto);
    bool ok = linea && kremoto_mandar(r, linea, err, es);
    if (linea) explicit_bzero(linea, largo);
    if (texto) explicit_bzero(texto, strlen(texto));
    free(linea);
    free(texto);
    return ok;
}

static void bucle(KRemoto* r, int* codigo, char* err, size_t es) {
    char escrito[TROZO];
    size_t n = 0;
    int64_t enviado = 0, oido = ahora_ms(), latido = oido;
    bool entrada = true;
    // Lo que llegó junto a la respuesta de abrir ya está leído: poll no lo diría.
    while (recibir_todo(r, codigo, err, es)) {
        int64_t ahora = ahora_ms(), espera = LATIDO_MS - (ahora - latido);
        if (n && ENTRE_ENVIOS_MS - (ahora - enviado) < espera) espera = ENTRE_ENVIOS_MS - (ahora - enviado);
        struct pollfd f[3] = { { kremoto_fd(r), POLLIN, 0 },
                               { entrada && n < sizeof escrito ? STDIN_FILENO : -1, POLLIN, 0 },
                               { g_aviso[0], POLLIN, 0 } };
        if (poll(f, 3, espera > 0 ? (int)espera : 0) < 0 && errno != EINTR) break;
        ahora = ahora_ms();
        if (f[0].revents) oido = ahora;
        if (f[2].revents) {
            char que[64], orden[64];
            ssize_t k = read(g_aviso[0], que, sizeof que);
            if (k > 0 && memchr(que, 'q', (size_t)k)) break;
            medida("resize", orden, sizeof orden);
            if (!kremoto_mandar(r, orden, err, es)) break;
        }
        if (f[1].revents) {
            ssize_t k = read(STDIN_FILENO, escrito + n, sizeof escrito - n);
            if (k > 0) n += (size_t)k;
            else if (k == 0 || (errno != EINTR && errno != EAGAIN)) entrada = false;   // ya nadie escribe
        }
        if (n && ahora - enviado >= ENTRE_ENVIOS_MS) {
            bool ok = mandar_escrito(r, escrito, n, err, es);
            explicit_bzero(escrito, n);
            n = 0;
            enviado = ahora;
            if (!ok) break;
        }
        if (ahora - oido > CALLADA_MS) {
            snprintf(err, es, "the connection was lost");
            break;
        }
        if (ahora - latido >= LATIDO_MS) {
            latido = ahora;
            if (!kremoto_latido(r, err, es)) break;
        }
    }
    explicit_bzero(escrito, sizeof escrito);
}

bool kremoto_terminal(KRemoto* r, int* codigo, char* err, size_t es) {
    char orden[64];
    struct termios antes, cruda;
    if (tcgetattr(STDIN_FILENO, &antes) != 0 || !isatty(STDOUT_FILENO)) {
        snprintf(err, es, "this only works in a terminal");
        return false;
    }
    medida("open", orden, sizeof orden);
    char* json = kremoto_pedir(r, orden, 15000, err, es);
    bool ok = json && strstr(json, "\"ok\":true");
    if (json && !ok) kremoto_error_de(json, err, es);
    free(json);
    if (!ok || pipe2(g_aviso, O_CLOEXEC | O_NONBLOCK) != 0) return false;

    static const int SENALES[] = { SIGWINCH, SIGTERM, SIGHUP };
    struct sigaction viejas[3], sa = { .sa_handler = al_cambiar, .sa_flags = SA_RESTART };
    sigemptyset(&sa.sa_mask);
    for (int i = 0; i < 3; i++) sigaction(SENALES[i], &sa, &viejas[i]);
    cruda = antes;
    cfmakeraw(&cruda);
    tcsetattr(STDIN_FILENO, TCSANOW, &cruda);   // sin tirar lo que ya se haya tecleado
    *codigo = -1;
    err[0] = '\0';
    bucle(r, codigo, err, es);
    tcsetattr(STDIN_FILENO, TCSADRAIN, &antes);
    for (int i = 0; i < 3; i++) sigaction(SENALES[i], &viejas[i], NULL);
    close(g_aviso[0]);
    close(g_aviso[1]);
    if (*codigo < 0 && !err[0]) snprintf(err, es, "the terminal was closed");
    return *codigo >= 0;
}
