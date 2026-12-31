// El registro: las últimas líneas de cada script y del demonio, en memoria, y
// el archivo daemon.log. Recoge lo que imprimen las VMs y los LOG_*.
#define _GNU_SOURCE
#include "interno.h"
#include "VMInstruction.h"
#include "vm_output.h"
#include "logging.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// ============================================================================
// Registro (últimas líneas)
// ============================================================================

static void registro_linea(KRegistro* r, const char* linea, size_t len) {
    if (len >= KREG_LINEA_MAX) len = KREG_LINEA_MAX - 1;
    char* copia = strndup(linea, len);
    if (!copia) return;
    size_t pos;
    if (r->n < KREG_LINEAS) {
        pos = (r->inicio + r->n) % KREG_LINEAS;
        r->n++;
    } else {
        pos = r->inicio;
        free(r->lineas[pos]);
        r->inicio = (r->inicio + 1) % KREG_LINEAS;
    }
    r->lineas[pos] = copia;
    r->total++;
}

static void kregistro_agregar(KRegistro* r, const char* texto, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = texto[i];
        if (c == '\n') {
            registro_linea(r, r->parcial, r->parcial_len);
            r->parcial_len = 0;
        } else if (r->parcial_len < KREG_LINEA_MAX - 1) {
            r->parcial[r->parcial_len++] = c;
        }
    }
}

void kregistro_liberar(KRegistro* r) {
    for (size_t i = 0; i < r->n; i++) free(r->lineas[(r->inicio + i) % KREG_LINEAS]);
    memset(r, 0, sizeof *r);
}

const char* kregistro_ultima(const KRegistro* r) {
    if (r->n == 0) return NULL;
    return r->lineas[(r->inicio + r->n - 1) % KREG_LINEAS];
}

void kregistro_json(const KRegistro* r, size_t n, JsonBuf* b) {
    if (n > r->n) n = r->n;
    json_buf_puts(b, "[");
    for (size_t i = r->n - n; i < r->n; i++) {
        if (i > r->n - n) json_buf_puts(b, ",");
        json_put_string(b, r->lineas[(r->inicio + i) % KREG_LINEAS]);
    }
    json_buf_puts(b, "]");
}

uint64_t kregistro_nuevas(const KRegistro* r, uint64_t desde, JsonBuf* b) {
    uint64_t nuevas = r->total > desde ? r->total - desde : 0;
    if (nuevas > r->n) nuevas = r->n;
    kregistro_json(r, (size_t)nuevas, b);
    return r->total;
}

// ============================================================================
// Salida de los scripts y registro de DataCore
// ============================================================================

// Quita los códigos de color (ESC [ ... letra): en un registro solo estorban.
static size_t sin_ansi(const char* in, size_t len, char* out) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        if (in[i] == 0x1b && i + 1 < len && in[i + 1] == '[') {
            i += 2;
            while (i < len && !((in[i] >= '@' && in[i] <= '~'))) i++;
            continue;
        }
        out[n++] = in[i];
    }
    return n;
}

static void escribir_log(const char* prefijo, const char* texto, size_t len) {
    if (!D.log) return;
    flockfile(D.log);
    if (prefijo) fprintf(D.log, "[%s] ", prefijo);
    fwrite(texto, 1, len, D.log);
    if (len == 0 || texto[len - 1] != '\n') fputc('\n', D.log);
    fflush(D.log);
    funlockfile(D.log);
}

static void salida_hook(struct VM* vm, const char* original, size_t len, void* user) {
    (void)user;
    char* texto = malloc(len + 1);
    if (!texto) return;
    len = sin_ansi(original, len, texto);
    char nombre[KNOMBRE_MAX + 1] = "";
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_de_vm(vm);
    if (s) {
        kregistro_agregar(&s->registro, texto, len);
        snprintf(nombre, sizeof nombre, "%s", s->nombre);
    }
    pthread_mutex_unlock(&D.lock);
    escribir_log(nombre[0] ? nombre : "?", texto, len);
    free(texto);
    kdemonio_avisar();   // para los que siguen el registro
}

// Las líneas del registro de DataCore llegan por partes (varios fprintf):
// se juntan por hilo hasta el salto de línea.
static _Thread_local char t_linea[KREG_LINEA_MAX];
static _Thread_local size_t t_linea_len = 0;

static void log_linea(const char* original, size_t len) {
    char linea[KREG_LINEA_MAX];
    len = sin_ansi(original, len, linea);
    struct VM* vm = vm_current();
    bool es_error = memmem(linea, len, "[ERROR]", 7) != NULL;
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_de_vm(vm);
    KRegistro* r = s ? &s->registro : &D.registro;
    registro_linea(r, linea, len);
    if (s && es_error) {
        // Lo que va después de "[ERROR] " es el mensaje.
        const char* msg = memmem(linea, len, "[ERROR]", 7) + 7;
        while (msg < linea + len && *msg == ' ') msg++;
        snprintf(s->ultimo_error, sizeof s->ultimo_error, "%.*s", (int)(linea + len - msg), msg);
        s->hubo_error = true;
    }
    char nombre[KNOMBRE_MAX + 1] = "";
    if (s) snprintf(nombre, sizeof nombre, "%s", s->nombre);
    pthread_mutex_unlock(&D.lock);
    escribir_log(nombre[0] ? nombre : NULL, linea, len);
    if (isatty(STDERR_FILENO)) {
        fwrite(linea, 1, len, stderr);
        fputc('\n', stderr);
    }
    kdemonio_avisar();
}

static ssize_t log_cookie_write(void* c, const char* buf, size_t size) {
    (void)c;
    for (size_t i = 0; i < size; i++) {
        if (buf[i] == '\n') {
            log_linea(t_linea, t_linea_len);
            t_linea_len = 0;
        } else if (t_linea_len < sizeof t_linea - 1) {
            t_linea[t_linea_len++] = buf[i];
        }
    }
    return (ssize_t)size;
}

static FILE* g_log_cookie = NULL;

void klog_quitar(void) {
    if (g_log_cookie) fclose(g_log_cookie);
    g_log_cookie = NULL;
}

void klog_instalar(void) {
    cookie_io_functions_t io = { .write = log_cookie_write };
    FILE* f = fopencookie(NULL, "w", io);
    g_log_cookie = f;
    if (!f) return;
    setvbuf(f, NULL, _IONBF, 0);   // cada fprintf llega en el hilo que lo hizo
    LogConfig config = {
        .min_level = getenv("VM_LOG_LEVEL") ? log_get_level() : LOG_LEVEL_INFO,
        .show_timestamp = true,
        .show_colors = false,
        .output = f,
    };
    log_configure(&config);
    vm_output_set_hook(salida_hook, NULL);
}
