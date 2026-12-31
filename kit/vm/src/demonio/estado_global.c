#include "demonio/estado_global.h"
#include "demonio/token.h"
#include "utils/json.h"
#include "logging.h"
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)
#define CUBETAS 4096

typedef struct Entrada {
    char* clave;
    char* json;
    char* dueno;
    uint64_t version;
    struct Entrada* sig;
} Entrada;

static struct {
    pthread_mutex_t lock;
    Entrada* cubetas[CUBETAS];
    size_t cuenta;
    uint64_t secuencia;
    bool sucio;
    time_t reintento;   // tras un guardado que falló: no antes de esta hora
    char* archivo;
    void (*aviso)(void);
} g = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
};

static uint32_t hash(const char* s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h % CUBETAS;
}

static Entrada* buscar(const char* clave, Entrada*** enlace) {
    Entrada** p = &g.cubetas[hash(clave)];
    while (*p && strcmp((*p)->clave, clave) != 0) p = &(*p)->sig;
    if (enlace) *enlace = p;
    return *p;
}

static void liberar_entrada(Entrada* e) {
    free(e->clave);
    free(e->json);
    free(e->dueno);
    free(e);
}

static size_t claves_de(const char* dueno) {
    size_t n = 0;
    for (size_t i = 0; i < CUBETAS; i++)
        for (Entrada* e = g.cubetas[i]; e; e = e->sig)
            if (e->dueno && strcmp(e->dueno, dueno) == 0) n++;
    return n;
}

// Pone una clave (con el candado puesto). Se queda con json.
static KEgRes poner(const char* clave, char* json, const char* dueno, char* err, size_t err_size) {
    Entrada** enlace;
    Entrada* e = buscar(clave, &enlace);
    if (!e) {
        if (g.cuenta >= KEG_CLAVES_MAX) {
            ERR("the global state is full (%d keys)", KEG_CLAVES_MAX);
            free(json);
            return KEG_ERROR;
        }
        if (dueno && claves_de(dueno) >= KEG_CLAVES_DUENO) {
            ERR("%s already has %d keys (the maximum)", dueno, KEG_CLAVES_DUENO);
            free(json);
            return KEG_ERROR;
        }
        e = calloc(1, sizeof *e);
        if (!e || !(e->clave = strdup(clave))) {
            free(e);
            free(json);
            ERR("out of memory");
            return KEG_ERROR;
        }
        e->dueno = dueno ? strdup(dueno) : NULL;
        *enlace = e;
        g.cuenta++;
    }
    free(e->json);
    e->json = json;
    e->version = ++g.secuencia;
    g.sucio = true;
    return KEG_OK;
}

static void avisar(void) {
    void (*aviso)(void) = g.aviso;
    pthread_mutex_unlock(&g.lock);
    if (aviso) aviso();
}

// ============================================================================
// Persistencia
// ============================================================================

typedef struct { const char* dueno; } CargaCtx;

static bool cargar_entrada(const char* clave, KValue valor, void* ud) {
    (void)ud;
    if (!kclave_valida(clave) || !dc_is_dict(valor)) return true;
    JsonBuf b;
    json_buf_init(&b);
    json_write(&b, dc_dict_get(valor, "v"));
    const char* dueno = json_get_string(valor, "d");
    poner(clave, json_buf_take(&b), dueno, NULL, 0);
    return true;
}

// Cada clave va en su línea (keg_guardar_si_cambio): las que se leen solas se
// salvan aunque el archivo entero no valga. Con el candado puesto.
static size_t recuperar(const char* texto, size_t len) {
    size_t antes = g.cuenta;
    const char* fin = texto + len;
    for (const char* p = texto; p < fin;) {
        const char* salto = memchr(p, '\n', (size_t)(fin - p));
        const char* q = salto ? salto : fin;
        const char* siguiente = salto ? salto + 1 : fin;
        // Sin la llave del principio, la coma ni la llave del final.
        if (p == texto && p < q && *p == '{') p++;
        if (q > p && q[-1] == ',') q--;
        else if (siguiente == fin && q > p + 1 && q[-1] == '}' && q[-2] == '}') q--;
        JsonBuf b;
        json_buf_init(&b);
        json_buf_puts(&b, "{");
        json_buf_put(&b, p, (size_t)(q - p));
        json_buf_puts(&b, "}");
        KValue una;
        if (b.data && json_parse(b.data, b.len, &una, NULL, 0)) {
            if (dc_is_dict(una)) dc_dict_foreach(una, cargar_entrada, NULL);
            dc_release(una);
        }
        json_buf_free(&b);
        p = siguiente;
    }
    return g.cuenta - antes;
}

// Aparta un archivo que no se puede leer, para no guardar encima de él.
static void apartar(const char* archivo) {
    char copia[PATH_MAX];
    int n = snprintf(copia, sizeof copia, "%s.corrupt-%lld", archivo, (long long)time(NULL));
    if (n > 0 && (size_t)n < sizeof copia && rename(archivo, copia) == 0) {
        LOG_ERROR("Global state: the damaged file is kept in %s", copia);
        return;
    }
    LOG_ERROR("Global state: could not set %s aside (%s); changes will NOT be saved", archivo, strerror(errno));
    pthread_mutex_lock(&g.lock);
    free(g.archivo);
    g.archivo = NULL;
    pthread_mutex_unlock(&g.lock);
}

bool keg_iniciar(const char* archivo) {
    pthread_mutex_lock(&g.lock);
    free(g.archivo);
    g.archivo = archivo ? strdup(archivo) : NULL;
    pthread_mutex_unlock(&g.lock);
    if (!archivo) return true;

    char err[256];
    size_t len = 0;
    char* texto = kleer_archivo(archivo, 256u * 1024 * 1024, &len, err, sizeof err);
    if (!texto) {
        struct stat st;
        if (lstat(archivo, &st) != 0 && errno == ENOENT) return true;   // primera vez: no hay archivo
        LOG_ERROR("Global state: %s", err);
        apartar(archivo);
        return false;
    }
    KValue obj;
    char perr[96];
    if (!json_parse(texto, len, &obj, perr, sizeof perr) || !dc_is_dict(obj)) {
        LOG_ERROR("Global state: %s is not valid (%s)", archivo, perr);
        dc_release(obj);
        apartar(archivo);
        pthread_mutex_lock(&g.lock);
        size_t n = recuperar(texto, len);
        g.sucio = true;
        pthread_mutex_unlock(&g.lock);
        LOG_WARN("Global state: %zu keys recovered", n);
        free(texto);
        return false;
    }
    pthread_mutex_lock(&g.lock);
    dc_dict_foreach(obj, cargar_entrada, NULL);
    g.sucio = false;
    pthread_mutex_unlock(&g.lock);
    dc_release(obj);
    free(texto);
    return true;
}

static void guardar(bool ya) {
    pthread_mutex_lock(&g.lock);
    if (!g.sucio || !g.archivo || (!ya && time(NULL) < g.reintento)) {
        pthread_mutex_unlock(&g.lock);
        return;
    }
    JsonBuf b;
    json_buf_init(&b);
    json_buf_puts(&b, "{");
    bool primero = true;
    for (size_t i = 0; i < CUBETAS; i++) {
        for (Entrada* e = g.cubetas[i]; e; e = e->sig) {
            // Lo temporal de los scripts sin instalar no se guarda.
            if (strncmp(e->clave, "tmp.", 4) == 0) continue;
            if (!primero) json_buf_puts(&b, ",\n");
            primero = false;
            json_put_string(&b, e->clave);
            json_buf_puts(&b, ":{\"v\":");
            json_buf_puts(&b, e->json);
            json_buf_puts(&b, ",\"d\":");
            json_put_string(&b, e->dueno);
            json_buf_puts(&b, "}");
        }
    }
    json_buf_puts(&b, "}\n");
    g.sucio = false;
    char* archivo = strdup(g.archivo);
    pthread_mutex_unlock(&g.lock);

    char err[256];
    if (!archivo || !kescribir_atomico(archivo, b.data, b.len, 0600, err, sizeof err)) {
        LOG_ERROR("Could not save the global state: %s", archivo ? err : "out of memory");
        pthread_mutex_lock(&g.lock);
        g.sucio = true;   // sigue sin guardar: se vuelve a intentar
        g.reintento = time(NULL) + 10;
        pthread_mutex_unlock(&g.lock);
    }
    free(archivo);
    json_buf_free(&b);
}

void keg_guardar_si_cambio(void) { guardar(false); }

void keg_cerrar(void) {
    guardar(true);
    pthread_mutex_lock(&g.lock);
    for (size_t i = 0; i < CUBETAS; i++) {
        Entrada* e = g.cubetas[i];
        while (e) {
            Entrada* sig = e->sig;
            liberar_entrada(e);
            e = sig;
        }
        g.cubetas[i] = NULL;
    }
    g.cuenta = 0;
    free(g.archivo);
    g.archivo = NULL;
    g.aviso = NULL;
    pthread_mutex_unlock(&g.lock);
}

// ============================================================================
// Operaciones
// ============================================================================

KEgRes keg_leer(const char* clave, char** json, uint64_t* version) {
    pthread_mutex_lock(&g.lock);
    Entrada* e = buscar(clave, NULL);
    if (version) *version = e ? e->version : 0;
    if (json) *json = e ? strdup(e->json) : NULL;
    pthread_mutex_unlock(&g.lock);
    return e ? KEG_OK : KEG_NO_EXISTE;
}

// Cuántos arreglos y objetos hay uno dentro de otro en un JSON válido.
static int niveles(const char* json) {
    int nivel = 0, maximo = 0;
    bool texto = false;
    for (const char* p = json; *p; p++) {
        if (texto) {
            if (*p == '\\' && p[1]) p++;
            else if (*p == '"') texto = false;
        } else if (*p == '"') texto = true;
        else if (*p == '[' || *p == '{') { if (++nivel > maximo) maximo = nivel; }
        else if (*p == ']' || *p == '}') nivel--;
    }
    return maximo;
}

KEgRes keg_escribir(const char* clave, const char* json, const char* dueno, char* err, size_t err_size) {
    if (!kclave_valida(clave)) {
        ERR("invalid key: use letters, digits, '.', '_' and '-' (at most %d)", KCLAVE_MAX);
        return KEG_ERROR;
    }
    size_t len = json ? strlen(json) : 0;
    if (len == 0 || len > KEG_VALOR_MAX) {
        ERR("the value takes %zu bytes (at most %d)", len, KEG_VALOR_MAX);
        return KEG_ERROR;
    }
    if (niveles(json) > KEG_NIVELES_MAX) {
        ERR("the value is nested too deeply (at most %d levels)", KEG_NIVELES_MAX);
        return KEG_ERROR;
    }
    char* copia = strdup(json);
    if (!copia) {
        ERR("out of memory");
        return KEG_ERROR;
    }
    pthread_mutex_lock(&g.lock);
    KEgRes r = poner(clave, copia, dueno, err, err_size);
    if (r != KEG_OK) {
        pthread_mutex_unlock(&g.lock);
        return r;
    }
    avisar();
    return KEG_OK;
}

KEgRes keg_borrar(const char* clave) {
    pthread_mutex_lock(&g.lock);
    Entrada** enlace;
    Entrada* e = buscar(clave, &enlace);
    if (!e) {
        pthread_mutex_unlock(&g.lock);
        return KEG_NO_EXISTE;
    }
    *enlace = e->sig;
    liberar_entrada(e);
    g.cuenta--;
    g.secuencia++;
    g.sucio = true;
    avisar();
    return KEG_OK;
}

uint64_t keg_version(const char* clave) {
    uint64_t v = 0;
    keg_leer(clave, NULL, &v);
    return v;
}

void keg_borrar_dueno(const char* dueno) {
    if (!dueno) return;
    pthread_mutex_lock(&g.lock);
    bool borrado = false;
    for (size_t i = 0; i < CUBETAS; i++) {
        Entrada** p = &g.cubetas[i];
        while (*p) {
            Entrada* e = *p;
            if (e->dueno && strcmp(e->dueno, dueno) == 0) {
                *p = e->sig;
                liberar_entrada(e);
                g.cuenta--;
                borrado = true;
            } else {
                p = &e->sig;
            }
        }
    }
    if (!borrado) {
        pthread_mutex_unlock(&g.lock);
        return;
    }
    g.secuencia++;
    g.sucio = true;
    avisar();
}

size_t keg_cuenta(void) {
    pthread_mutex_lock(&g.lock);
    size_t n = g.cuenta;
    pthread_mutex_unlock(&g.lock);
    return n;
}

void keg_set_aviso(void (*aviso)(void)) {
    pthread_mutex_lock(&g.lock);
    g.aviso = aviso;
    pthread_mutex_unlock(&g.lock);
}
