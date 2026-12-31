// Las conexiones guardadas: ver guardados.h.
#define _GNU_SOURCE
#include "guardados.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "utils/json.h"

#define NOMBRE_MAX  64
#define ARCHIVO_MAX (64u * 1024)

bool kremoto_es_nombre(const char* texto) { return texto && *texto && !strstr(texto, "://"); }

bool kremoto_nombre_valido(const char* n) {
    if (!n || !*n || *n == '.' || *n == '-' || strlen(n) > NOMBRE_MAX) return false;
    return n[strspn(n, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")] == '\0';
}

// La ruta de NOMBRE + fin; con nombre NULL, la carpeta. false si no hay o no cabe.
static bool ruta(const char* nombre, const char* fin, char out[PATH_MAX]) {
    const char* base = getenv("XDG_CONFIG_HOME");
    const char* medio = "";
    if (!base || *base != '/') {
        base = getenv("HOME");
        medio = "/.config";
        if (!base || *base != '/') return false;
    }
    int n = snprintf(out, PATH_MAX, "%s%s/kintsugi/remotes%s%s%s", base, medio, nombre ? "/" : "",
                     nombre ? nombre : "", nombre ? fin : "");
    return n > 0 && n < PATH_MAX;
}

bool kremoto_guardado_existe(const char* nombre) {
    char json[PATH_MAX];
    return kremoto_nombre_valido(nombre) && ruta(nombre, ".json", json) && access(json, F_OK) == 0;
}

static int por_nombre(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

char** kremoto_guardados(size_t* n) {
    *n = 0;
    char carpeta[PATH_MAX];
    DIR* d = ruta(NULL, "", carpeta) ? opendir(carpeta) : NULL;
    char** lista = NULL;
    for (struct dirent* e; d && (e = readdir(d));) {
        size_t largo = strlen(e->d_name);
        if (largo < 6 || strcmp(e->d_name + largo - 5, ".json") != 0) continue;
        char* nombre = strndup(e->d_name, largo - 5);
        char** mas = kremoto_nombre_valido(nombre) ? realloc(lista, (*n + 1) * sizeof *lista) : NULL;
        if (!mas) {
            free(nombre);
            continue;
        }
        lista = mas;
        lista[(*n)++] = nombre;
    }
    if (d) closedir(d);
    if (*n) qsort(lista, *n, sizeof *lista, por_nombre);
    return lista;
}

static char* leer_archivo(const char* path) {
    FILE* f = fopen(path, "re");
    if (!f) return NULL;
    char* b = malloc(ARCHIVO_MAX + 1);
    size_t n = b ? fread(b, 1, ARCHIVO_MAX + 1, f) : 0;
    bool ok = b && !ferror(f) && n <= ARCHIVO_MAX;
    fclose(f);
    if (!ok) {
        free(b);
        return NULL;
    }
    b[n] = '\0';
    return b;
}

bool kremoto_guardado_leer(const char* nombre, KRemotoGuardado* out, char* err, size_t es) {
    memset(out, 0, sizeof *out);
    if (!kremoto_nombre_valido(nombre)) {
        snprintf(err, es, "\"%.80s\" is not an address (wss://HOST:PORT/) nor the name of a saved connection", nombre ? nombre : "");
        return false;
    }
    char path[PATH_MAX];
    if (!ruta(nombre, ".json", path) || access(path, F_OK) != 0) {
        snprintf(err, es, "there is no saved connection called \"%s\" (kintsugictl remote connect HOST --name %s)", nombre, nombre);
        return false;
    }
    char* texto = leer_archivo(path);
    KValue v = KV_NULL;
    if (texto && json_parse(texto, strlen(texto), &v, NULL, 0) && dc_is_dict(v)) {
        const char* url = json_get_string(v, "url");
        const char* token = json_get_string(v, "token");
        const char* ca = json_get_string(v, "ca");
        if (url && token) {
            out->url = strdup(url);
            out->token = strdup(token);
            out->ca = strdup(ca ? ca : "");
            int64_t caduca = 0;
            if (json_get_int(v, "expires", &caduca)) out->caduca = caduca;
        }
    }
    dc_release(v);
    free(texto);
    if (out->url && out->token && out->ca) return true;
    kremoto_guardado_soltar(out);
    snprintf(err, es, "the saved connection \"%s\" cannot be read (%.300s)", nombre, path);
    return false;
}

void kremoto_guardado_soltar(KRemotoGuardado* g) {
    free(g->url);
    free(g->token);
    free(g->ca);
    memset(g, 0, sizeof *g);
}

// Las carpetas que falten; la última solo para el usuario, también si ya existía.
static bool crear_carpeta(char* path) {
    for (char* p = path + 1; (p = strchr(p, '/')); p++) {
        *p = '\0';
        bool ok = mkdir(path, 0755) == 0 || errno == EEXIST;
        *p = '/';
        if (!ok) return false;
    }
    if (mkdir(path, 0700) != 0 && errno != EEXIST) return false;
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode) && ((st.st_mode & 077) == 0 || chmod(path, 0700) == 0);
}

// `datos` en un archivo nuevo de la carpeta (0600), cuya ruta queda en tmp.
static bool escribir_nuevo(const char* datos, char tmp[PATH_MAX]) {
    if (!ruta(".new-XXXXXX", "", tmp)) {
        tmp[0] = '\0';
        return false;
    }
    int fd = mkostemp(tmp, O_CLOEXEC);   // 0600
    if (fd < 0) {
        tmp[0] = '\0';
        return false;
    }
    size_t n = strlen(datos), hecho = 0;
    while (hecho < n) {
        ssize_t k = write(fd, datos + hecho, n - hecho);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        hecho += (size_t)k;
    }
    bool ok = hecho == n && fsync(fd) == 0;
    return close(fd) == 0 && ok;
}

bool kremoto_guardar(const char* nombre, const char* url, const char* token, const char* certificado,
                     long long caduca, char* ca, char* err, size_t es) {
    char carpeta[PATH_MAX], json[PATH_MAX], nuevo_pem[PATH_MAX] = "", nuevo_json[PATH_MAX] = "";
    if (!kremoto_nombre_valido(nombre)) {
        snprintf(err, es, "invalid name: \"%.80s\"", nombre ? nombre : "");
        return false;
    }
    if (!ruta(NULL, "", carpeta) || !ruta(nombre, ".json", json) || !ruta(nombre, ".pem", ca)) {
        snprintf(err, es, "there is no folder for your settings (HOME)");
        return false;
    }
    JsonBuf b;
    json_buf_init(&b);
    json_buf_puts(&b, "{\"url\":");
    json_put_string(&b, url);
    json_buf_puts(&b, ",\"token\":");
    json_put_string(&b, token);
    json_buf_puts(&b, ",\"ca\":");
    json_put_string(&b, ca);
    json_buf_printf(&b, ",\"expires\":%lld}\n", caduca);
    char* texto = json_buf_take(&b);
    errno = 0;
    bool ok = texto && crear_carpeta(carpeta) && escribir_nuevo(certificado, nuevo_pem) && escribir_nuevo(texto, nuevo_json) &&
              rename(nuevo_pem, ca) == 0 && (nuevo_pem[0] = '\0', rename(nuevo_json, json) == 0) && (nuevo_json[0] = '\0', true);
    if (!ok) snprintf(err, es, "cannot save in %.300s: %s", carpeta, strerror(errno ? errno : ENOMEM));
    if (nuevo_pem[0]) unlink(nuevo_pem);
    if (nuevo_json[0]) unlink(nuevo_json);
    free(texto);
    return ok;
}
