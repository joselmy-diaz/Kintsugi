// audit.log: una línea JSON por cada acción que cambia algo o se niega. Nunca
// lleva claves, contraseñas ni el contenido de nada. Al pasar de
// AUDITORIA_MAX se guarda como audit.log.1 y se empieza otro.
#define _GNU_SOURCE
#include "interno.h"
#include "logging.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AUDITORIA_MAX (8 * 1024 * 1024)
#define AUDITORIA_LEER (256 * 1024)
#define NEGADAS_POR_MINUTO 30   // de cada uno: insistir no borra lo anterior a base de llenar el archivo
#define CUPOS_MAX 64
#define TEXTO_MAX 256

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;

static void ruta_de(char* out, size_t size, const char* fin) {
    snprintf(out, size, "%s/audit.log%s", D.op.rutas.log_dir, fin);
}

// Las negadas de este minuto, de cada uno: el que insiste no tapa a los demás.
typedef struct {
    char quien[KNOMBRE_MAX + 16];
    int  negadas;
} Cupo;
static Cupo cupos[CUPOS_MAX];
static size_t n_cupos;
static time_t minuto;

static void hora_de(time_t t, char out[32]) {
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, 32, "%Y-%m-%dT%H:%M:%S%z", &tm);
}

// Con mx.
static bool cabe_negada(const char* quien) {
    size_t i = 0;
    while (i < n_cupos && strcmp(cupos[i].quien, quien) != 0) i++;
    if (i == CUPOS_MAX) i--;   // muchos distintos: los últimos comparten uno
    else if (i == n_cupos) {
        snprintf(cupos[i].quien, sizeof cupos[i].quien, "%s", quien);
        cupos[i].negadas = 0;
        n_cupos++;
    }
    return ++cupos[i].negadas <= NEGADAS_POR_MINUTO;
}

void kauditoria_revisar(void) {
    time_t ahora = time(NULL);
    Cupo pasados[CUPOS_MAX];
    size_t n = 0;
    pthread_mutex_lock(&mx);
    if (ahora / 60 != minuto) {
        for (size_t i = 0; i < n_cupos; i++)
            if (cupos[i].negadas > NEGADAS_POR_MINUTO) pasados[n++] = cupos[i];
        n_cupos = 0;
        minuto = ahora / 60;
    }
    pthread_mutex_unlock(&mx);
    char hora[32];
    hora_de(ahora, hora);
    for (size_t i = 0; i < n; i++) {
        char cuantas[64];
        snprintf(cuantas, sizeof cuantas, "%d more in a minute, not written", pasados[i].negadas - NEGADAS_POR_MINUTO);
        kauditar_hora(hora, pasados[i].quien, "", "denied", "", false, cuantas);
    }
}

bool kauditar(const char* quien, const char* modulo, const char* accion, const char* objetivo,
              bool hecho, const char* motivo) {
    if (!hecho) {
        pthread_mutex_lock(&mx);
        bool cabe = cabe_negada(quien);
        pthread_mutex_unlock(&mx);
        if (!cabe) return false;
    }
    char hora[32];
    hora_de(time(NULL), hora);
    kauditar_hora(hora, quien, modulo, accion, objetivo, hecho, motivo);
    return true;
}

// Como mucho `max` bytes, sin partir un carácter: el objetivo lo escribe quien pide.
static void poner_corto(JsonBuf* b, const char* texto, size_t max) {
    char corto[TEXTO_MAX + 4];
    size_t n = strnlen(texto, max + 1);
    if (n <= max) {
        json_put_string(b, texto);
        return;
    }
    n = max;
    while (n && ((unsigned char)texto[n] & 0xC0) == 0x80) n--;
    snprintf(corto, sizeof corto, "%.*s...", (int)n, texto);
    json_put_string(b, corto);
}

void kauditar_hora(const char* hora, const char* quien, const char* modulo, const char* accion,
                   const char* objetivo, bool hecho, const char* motivo) {
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"time\":");
    poner_corto(&b, hora, 128);
    json_buf_puts(&b, ",\"who\":");
    poner_corto(&b, quien, 128);
    json_buf_puts(&b, ",\"through\":");
    poner_corto(&b, modulo, 128);
    json_buf_puts(&b, ",\"action\":");
    poner_corto(&b, accion, 128);
    json_buf_puts(&b, ",\"target\":");
    poner_corto(&b, objetivo, 128);
    json_buf_printf(&b, ",\"done\":%s,\"why\":", hecho ? "true" : "false");
    poner_corto(&b, motivo, TEXTO_MAX);
    json_buf_puts(&b, "}\n");
    char ruta[PATH_MAX + 16], vieja[PATH_MAX + 16];
    ruta_de(ruta, sizeof ruta, "");
    pthread_mutex_lock(&mx);
    struct stat st;
    if (stat(ruta, &st) == 0 && st.st_size > AUDITORIA_MAX) {
        ruta_de(vieja, sizeof vieja, ".1");
        rename(ruta, vieja);
    }
    int fd = open(ruta, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0640);
    bool ok = fd >= 0 && b.data && write(fd, b.data, b.len) == (ssize_t)b.len;
    int fallo = errno;
    if (fd >= 0) close(fd);
    pthread_mutex_unlock(&mx);
    if (!ok) LOG_ERROR("%s: %s", ruta, strerror(fallo));
    json_buf_free(&b);
}

void kauditoria_json(size_t n, JsonBuf* b) {
    char ruta[PATH_MAX + 16];
    ruta_de(ruta, sizeof ruta, "");
    char* texto = malloc(AUDITORIA_LEER + 1);
    ssize_t leido = 0;
    pthread_mutex_lock(&mx);
    int fd = open(ruta, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        struct stat st;
        off_t desde = fstat(fd, &st) == 0 && st.st_size > AUDITORIA_LEER ? st.st_size - AUDITORIA_LEER : 0;
        if (texto) leido = pread(fd, texto, AUDITORIA_LEER, desde);
        close(fd);
    }
    pthread_mutex_unlock(&mx);
    json_buf_puts(b, "[");
    if (texto && leido > 0) {
        texto[leido] = '\0';
        // El principio de cada una de las últimas n líneas enteras.
        char* fin = strrchr(texto, '\n');
        char* inicio = fin;
        size_t cuantas = 0;
        while (inicio && inicio > texto && cuantas < n) {
            char* antes = memrchr(texto, '\n', (size_t)(inicio - texto));
            if (!antes && leido == AUDITORIA_LEER) break;   // cortada por el principio
            cuantas++;
            inicio = antes ? antes : texto;
            if (!antes) break;
        }
        bool primera = true;
        if (cuantas) {
            *fin = '\0';
            for (char* resto = *inicio == '\n' ? inicio + 1 : inicio, *linea; (linea = strsep(&resto, "\n"));) {
                if (*linea != '{') continue;
                if (!primera) json_buf_puts(b, ",");
                primera = false;
                json_buf_puts(b, linea);
            }
        }
    }
    json_buf_puts(b, "]");
    free(texto);
}
