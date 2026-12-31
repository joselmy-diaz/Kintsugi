// Los archivos de una carpeta compartida: ver demonio/archivos.h.
#define _GNU_SOURCE
#include "demonio/archivos.h"
#include "utils/base64.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/openat2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

#define PARTE         ".kintsugi-part-"
#define PARTE_VIEJA_S (24 * 3600)      // una escritura que nadie acabó
#define PAGINA        (40u * 1024)     // lo que ocupa una página de una lista
#define ENTRADAS_MAX  200000
#define QUITAR_MAX    2000             // cosas por llamada
#define HONDO_MAX     64
#define COPIA_TROZO   (256u * 1024)
#define COPIA_MAX     (64 * 1024 * 1024)   // por llamada: un módulo tiene 5 s

// ----------------------------------------------------------------------------
// Abrir sin salir de la raíz
// ----------------------------------------------------------------------------

static const char* motivo(int e) {
    switch (e) {
        case ENOENT: case ENOTDIR: return "it does not exist";
        case ELOOP: case EXDEV: return "a link cannot be followed out of a shared folder";
        case EACCES: case EPERM: return "Kintsugi has no access to it";
        case EROFS: return "it cannot be changed";
        case EEXIST: case ENOTEMPTY: return "it already exists";
        default: return strerror(e);
    }
}

// Cada parte de `rel`: ni vacía, ni "." ni "..", ni oculta si no se puede. openat2 ya no deja
// salir: esto es para no llegar a lo oculto ni a una escritura a medias, y para decirlo claro.
static bool rel_valido(KRuta r, char* err, size_t err_size) {
    if (!r.raiz || r.raiz[0] != '/' || !r.rel || strlen(r.rel) >= PATH_MAX) {
        ERR("not a path");
        return false;
    }
    for (const char* p = r.rel; *p;) {
        size_t n = strcspn(p, "/");
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.') || (p[n] && !p[n + 1])) {
            ERR("not a path");
            return false;
        }
        if ((p[0] == '.' && !r.ocultos) || strncmp(p, PARTE, strlen(PARTE)) == 0) {
            ERR("hidden files are not shared");
            return false;
        }
        p += n + (p[n] == '/');
    }
    return true;
}

static int abrir_en(int raiz, const char* rel, uint64_t flags, uint64_t modo) {
    struct open_how como = {
        .flags = flags | O_CLOEXEC,
        .mode = modo,
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS,
    };
    int fd;
    // EAGAIN: algo cambió de sitio mientras se resolvía.
    for (int i = 0; (fd = (int)syscall(SYS_openat2, raiz, *rel ? rel : ".", &como, sizeof como)) < 0 &&
                    (errno == EAGAIN || errno == EINTR) && i < 32; i++) {}
    return fd;
}

static int abrir_raiz(const char* raiz) {
    struct open_how como = { .flags = O_PATH | O_DIRECTORY | O_CLOEXEC, .resolve = RESOLVE_NO_SYMLINKS };
    return (int)syscall(SYS_openat2, AT_FDCWD, raiz, &como, sizeof como);
}

static int abrir(KRuta r, uint64_t flags, char* err, size_t err_size) {
    if (!rel_valido(r, err, err_size)) return -1;
    int raiz = abrir_raiz(r.raiz);
    int fd = raiz < 0 ? -1 : abrir_en(raiz, r.rel, flags, 0);
    int e = errno;
    if (raiz >= 0) close(raiz);
    if (fd < 0) ERR("%s", motivo(e));
    return fd;
}

// La carpeta de algo y su nombre: para crear, borrar o cambiar de sitio. La raíz no se toca.
static int abrir_padre(KRuta r, const char** nombre, char* err, size_t err_size) {
    if (!rel_valido(r, err, err_size)) return -1;
    if (!*r.rel) {
        ERR("a shared folder cannot be changed");
        return -1;
    }
    char padre[PATH_MAX];
    snprintf(padre, sizeof padre, "%s", r.rel);
    char* barra = strrchr(padre, '/');
    *nombre = barra ? r.rel + (barra - padre) + 1 : r.rel;
    if (strlen(*nombre) > NAME_MAX) {
        ERR("that name is too long");
        return -1;
    }
    if (barra) *barra = '\0';
    else padre[0] = '\0';
    return abrir((KRuta){ r.raiz, padre, r.ocultos }, O_RDONLY | O_DIRECTORY, err, err_size);
}

// ----------------------------------------------------------------------------
// Mirar
// ----------------------------------------------------------------------------

static bool utf8_valido(const char* s) {
    const unsigned char* p = (const unsigned char*)s;
    while (*p) {
        int n = *p < 0x80 ? 0 : (*p >= 0xC2 && *p < 0xE0) ? 1 : (*p & 0xF0) == 0xE0 ? 2 : (*p >= 0xF0 && *p < 0xF5) ? 3 : -1;
        if (n < 0 || (*p == 0xE0 && p[1] < 0xA0) || (*p == 0xED && p[1] > 0x9F) || (*p == 0xF0 && p[1] < 0x90) ||
            (*p == 0xF4 && p[1] > 0x8F)) return false;
        for (p++; n > 0; n--, p++)
            if ((*p & 0xC0) != 0x80) return false;
    }
    return true;
}

static void entrada(JsonBuf* b, const char* nombre, const struct stat* st) {
    json_buf_puts(b, "{\"name\":");
    json_put_string(b, nombre);
    json_buf_printf(b, ",\"dir\":%s,\"link\":%s,\"size\":%lld,\"modified\":%lld,\"mode\":%u}",
                    S_ISDIR(st->st_mode) ? "true" : "false", S_ISLNK(st->st_mode) ? "true" : "false",
                    (long long)st->st_size, (long long)st->st_mtime, (unsigned)(st->st_mode & 07777));
}

bool karchivos_info(KRuta r, JsonBuf* b, char* err, size_t err_size) {
    int fd = abrir(r, O_PATH | O_NOFOLLOW, err, err_size);
    if (fd < 0) return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0;
    if (!ok) ERR("%s", motivo(errno));
    close(fd);
    const char* barra = strrchr(*r.rel ? r.rel : r.raiz, '/');
    if (ok) entrada(b, barra ? barra + 1 : r.rel, &st);
    return ok;
}

static int por_nombre(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static bool se_ve(const char* nombre, bool ocultos) {
    if (!strcmp(nombre, ".") || !strcmp(nombre, "..") || !strncmp(nombre, PARTE, strlen(PARTE))) return false;
    return (ocultos || nombre[0] != '.') && utf8_valido(nombre);
}

bool karchivos_listar(KRuta r, const char* despues, JsonBuf* b, char* err, size_t err_size) {
    int fd = abrir(r, O_RDONLY | O_DIRECTORY, err, err_size);
    if (fd < 0) return false;
    DIR* d = fdopendir(fd);
    if (!d) {
        close(fd);
        ERR("%s", strerror(errno));
        return false;
    }
    char** nombres = NULL;
    size_t n = 0, cabe = 0;
    bool ok = true;
    for (struct dirent* e; ok && (e = readdir(d));) {
        if (!se_ve(e->d_name, r.ocultos)) continue;
        if (n == ENTRADAS_MAX) {
            ERR("that folder has too many files");
            ok = false;
            break;
        }
        if (n == cabe) {
            char** mas = realloc(nombres, (cabe = cabe ? cabe * 2 : 64) * sizeof *mas);
            if (mas) nombres = mas;
            ok = mas != NULL;
        }
        if (ok) ok = (nombres[n] = strdup(e->d_name)) != NULL;
        if (ok) n++;
        else ERR("out of memory");
    }
    if (ok) {
        if (n) qsort(nombres, n, sizeof *nombres, por_nombre);
        size_t i = 0, empieza = b->len;
        while (i < n && *despues && strcmp(nombres[i], despues) <= 0) i++;
        json_buf_puts(b, "{\"items\":[");
        const char* ultimo = NULL;
        for (; i < n && b->len - empieza < PAGINA; i++) {
            struct stat st;
            if (fstatat(dirfd(d), nombres[i], &st, AT_SYMLINK_NOFOLLOW) != 0) continue;   // se fue mientras
            if (ultimo) json_buf_puts(b, ",");
            entrada(b, ultimo = nombres[i], &st);
        }
        json_buf_puts(b, "],\"next\":");
        if (i < n && ultimo) json_put_string(b, ultimo);
        else json_buf_puts(b, "null");
        json_buf_printf(b, ",\"total\":%zu}", n);
    }
    for (size_t i = 0; i < n; i++) free(nombres[i]);
    free(nombres);
    closedir(d);
    return ok;
}

static void sello(JsonBuf* b, const struct stat* st) {
    json_buf_printf(b, "\"size\":%lld,\"stamp\":\"%llx-%lld-%lld.%09ld\"", (long long)st->st_size, (unsigned long long)st->st_ino,
                    (long long)st->st_size, (long long)st->st_mtim.tv_sec, st->st_mtim.tv_nsec);
}

bool karchivos_leer(KRuta r, int64_t desde, size_t cuanto, JsonBuf* b, char* err, size_t err_size) {
    if (desde < 0 || cuanto == 0 || cuanto > KARCHIVOS_TROZO) {
        ERR("from 1 to %u bytes at a time", KARCHIVOS_TROZO);
        return false;
    }
    // Sin O_NONBLOCK, abrir una tubería se quedaría esperando.
    int fd = abrir(r, O_RDONLY | O_NONBLOCK | O_NOCTTY, err, err_size);
    if (fd < 0) return false;
    struct stat st;
    char* datos = malloc(cuanto);
    bool ok = datos && fstat(fd, &st) == 0;
    if (!ok) ERR("%s", datos ? strerror(errno) : "out of memory");
    else if (!S_ISREG(st.st_mode)) {
        ERR("not a file");
        ok = false;
    }
    size_t n = 0;
    while (ok && n < cuanto) {
        ssize_t k = pread(fd, datos + n, cuanto - n, desde + (off_t)n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) {
            ERR("%s", strerror(errno));
            ok = false;
        }
        if (k <= 0) break;
        n += (size_t)k;
    }
    close(fd);
    char* texto = ok ? base64_encode(datos, n) : NULL;
    if (ok && !texto) ERR("out of memory");
    ok = ok && texto;
    if (ok) {
        json_buf_puts(b, "{\"data\":\"");
        json_buf_puts(b, texto);
        json_buf_puts(b, "\",");
        sello(b, &st);
        json_buf_printf(b, ",\"end\":%s}", desde + (int64_t)n >= st.st_size ? "true" : "false");
    }
    free(texto);
    free(datos);
    return ok;
}

// ----------------------------------------------------------------------------
// Cambiar
// ----------------------------------------------------------------------------

static bool parte_nombre(const char* parte, char out[64], char* err, size_t err_size) {
    if (!parte || strlen(parte) != KARCHIVOS_PARTE || strspn(parte, "0123456789abcdef") != KARCHIVOS_PARTE) {
        ERR("not a write in progress");
        return false;
    }
    snprintf(out, 64, PARTE "%s", parte);
    return true;
}

// Las que alguien dejó a medias hace más de un día en esta carpeta.
static void quitar_viejas(int carpeta) {
    int fd = openat(carpeta, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* d = fd < 0 ? NULL : fdopendir(fd);
    if (!d) {
        if (fd >= 0) close(fd);
        return;
    }
    time_t ahora = time(NULL);
    struct stat st;
    for (struct dirent* e; (e = readdir(d));)
        if (!strncmp(e->d_name, PARTE, strlen(PARTE)) && fstatat(carpeta, e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISREG(st.st_mode) && st.st_uid == geteuid() && ahora - st.st_mtime > PARTE_VIEJA_S)
            unlinkat(carpeta, e->d_name, 0);
    closedir(d);
}

// La parte de un archivo nuevo, abierta para seguir en `desde`. *carpeta queda abierta (o -1).
static int abrir_parte(KRuta r, char parte[KARCHIVOS_PARTE + 1], int64_t desde, int* carpeta, char* err, size_t err_size) {
    const char* nombre;
    char temporal[64];
    if ((*carpeta = abrir_padre(r, &nombre, err, err_size)) < 0) return -1;
    if (desde == 0) quitar_viejas(*carpeta);
    if (desde == 0 && !parte[0]) {
        unsigned char azar[KARCHIVOS_PARTE / 2];
        if (getrandom(azar, sizeof azar, 0) != (ssize_t)sizeof azar) {
            ERR("%s", strerror(errno));
            return -1;
        }
        for (size_t i = 0; i < sizeof azar; i++) snprintf(parte + 2 * i, 3, "%02x", azar[i]);
    }
    if (!parte_nombre(parte, temporal, err, err_size)) return -1;
    int fd = abrir_en(*carpeta, temporal, O_WRONLY | O_NONBLOCK | (desde == 0 ? O_CREAT | O_EXCL : 0), desde == 0 ? 0664 : 0);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        ERR("%s", motivo(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    // Con enlaces, escribir cambiaría otro archivo.
    if (S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_uid == geteuid() && st.st_size == desde) return fd;
    ERR("the file does not continue there");
    close(fd);
    return -1;
}

// Lo escrito a medias se quita: así repetir el trozo vale, y uno que no llegó a empezar no se queda.
static void cerrar_parte(int fd, int carpeta, const char* parte, int64_t desde, bool ok) {
    char temporal[64];
    if (fd >= 0) {
        if (!ok && ftruncate(fd, desde) != 0) {}
        close(fd);
        if (!ok && desde == 0 && parte_nombre(parte, temporal, NULL, 0)) unlinkat(carpeta, temporal, 0);
    }
    if (carpeta >= 0) close(carpeta);
}

bool karchivos_escribir(KRuta r, char parte[KARCHIVOS_PARTE + 1], int64_t desde, const void* datos, size_t n,
                        char* err, size_t err_size) {
    if (n > KARCHIVOS_TROZO || desde < 0) {
        ERR("at most %u bytes at a time", KARCHIVOS_TROZO);
        return false;
    }
    int carpeta, fd = abrir_parte(r, parte, desde, &carpeta, err, err_size);
    bool ok = fd >= 0;
    for (size_t hecho = 0; ok && hecho < n;) {
        ssize_t k = pwrite(fd, (const char*)datos + hecho, n - hecho, desde + (off_t)hecho);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) {
            ERR("%s", strerror(k < 0 ? errno : EIO));
            ok = false;
        } else hecho += (size_t)k;
    }
    cerrar_parte(fd, carpeta, parte, desde, ok);
    return ok;
}

bool karchivos_copiar(KRuta de, KRuta a, char parte[KARCHIVOS_PARTE + 1], int64_t desde, JsonBuf* b,
                      char* err, size_t err_size) {
    if (desde < 0) {
        ERR("not a copy");
        return false;
    }
    int origen = abrir(de, O_RDONLY | O_NONBLOCK | O_NOCTTY, err, err_size);
    if (origen < 0) return false;
    struct stat st;
    if (fstat(origen, &st) != 0 || !S_ISREG(st.st_mode)) {
        ERR("not a file");
        close(origen);
        return false;
    }
    int carpeta, fd = abrir_parte(a, parte, desde, &carpeta, err, err_size);
    bool ok = fd >= 0;
    char* datos = ok ? malloc(COPIA_TROZO) : NULL;
    int64_t en = desde;
    for (bool fin = false; ok && !fin && en - desde < COPIA_MAX;) {
        ssize_t k = datos ? pread(origen, datos, COPIA_TROZO, en) : -1;
        if (k < 0 && datos && errno == EINTR) continue;
        fin = k == 0;
        for (ssize_t hecho = 0; k >= 0 && hecho < k;) {
            ssize_t w = pwrite(fd, datos + hecho, (size_t)(k - hecho), en + hecho);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) k = -1;
            else hecho += w;
        }
        if (k < 0) {
            ERR("%s", strerror(errno));
            ok = false;
        } else en += k;
    }
    free(datos);
    close(origen);
    cerrar_parte(fd, carpeta, parte, desde, ok);
    if (ok) {
        json_buf_printf(b, "{\"part\":\"%s\",\"at\":%lld,", parte, (long long)en);
        sello(b, &st);
        json_buf_printf(b, ",\"done\":%s}", en >= st.st_size ? "true" : "false");
    }
    return ok;
}

static bool renombrar(int de, const char* n1, int a, const char* n2, bool reemplazar, char* err, size_t err_size) {
    if (syscall(SYS_renameat2, de, n1, a, n2, reemplazar ? 0u : (unsigned)RENAME_NOREPLACE) == 0) return true;
    ERR("%s", errno == EXDEV ? "it is on another disk: copy it" : errno == EINVAL ? "a folder cannot go inside itself" : motivo(errno));
    return false;
}

bool karchivos_acabar(KRuta r, const char* parte, bool reemplazar, char* err, size_t err_size) {
    const char* nombre;
    char temporal[64];
    if (!parte_nombre(parte, temporal, err, err_size)) return false;
    int carpeta = abrir_padre(r, &nombre, err, err_size);
    if (carpeta < 0) return false;
    int fd = abrir_en(carpeta, temporal, O_RDONLY | O_NONBLOCK, 0);
    bool ok = fd >= 0 && fsync(fd) == 0;
    if (!ok) ERR("%s", motivo(errno));
    if (fd >= 0) close(fd);
    ok = ok && renombrar(carpeta, temporal, carpeta, nombre, reemplazar, err, err_size);
    close(carpeta);
    return ok;
}

bool karchivos_descartar(KRuta r, const char* parte, char* err, size_t err_size) {
    const char* nombre;
    char temporal[64];
    if (!parte_nombre(parte, temporal, err, err_size)) return false;
    int carpeta = abrir_padre(r, &nombre, err, err_size);
    if (carpeta < 0) return false;
    bool ok = unlinkat(carpeta, temporal, 0) == 0;
    if (!ok) ERR("%s", motivo(errno));
    close(carpeta);
    return ok;
}

bool karchivos_carpeta(KRuta r, char* err, size_t err_size) {
    const char* nombre;
    int carpeta = abrir_padre(r, &nombre, err, err_size);
    if (carpeta < 0) return false;
    bool ok = mkdirat(carpeta, nombre, 0775) == 0;
    if (!ok) ERR("%s", motivo(errno));
    close(carpeta);
    return ok;
}

bool karchivos_mover(KRuta de, KRuta a, char* err, size_t err_size) {
    const char *n1, *n2;
    int c1 = abrir_padre(de, &n1, err, err_size);
    int c2 = c1 < 0 ? -1 : abrir_padre(a, &n2, err, err_size);
    bool ok = c2 >= 0 && renombrar(c1, n1, c2, n2, false, err, err_size);
    if (c1 >= 0) close(c1);
    if (c2 >= 0) close(c2);
    return ok;
}

// 1: quitado; 0: se acabó el cupo; -1: no se puede (errno).
static int quitar(int carpeta, const char* nombre, int* cupo, int hondo) {
    if (--*cupo < 0) return 0;
    if (unlinkat(carpeta, nombre, 0) == 0) return 1;
    if (errno != EISDIR && errno != EPERM) return -1;
    if (hondo == HONDO_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = abrir_en(carpeta, nombre, O_RDONLY | O_DIRECTORY, 0);
    DIR* d = fd < 0 ? NULL : fdopendir(fd);
    if (!d) {
        int e = errno;
        if (fd >= 0) close(fd);
        errno = e;
        return -1;
    }
    int r = 1;
    for (struct dirent* e; r == 1 && (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) r = quitar(dirfd(d), e->d_name, cupo, hondo + 1);
    int e = errno;
    closedir(d);
    errno = e;
    return r == 1 ? (unlinkat(carpeta, nombre, AT_REMOVEDIR) == 0 ? 1 : -1) : r;
}

bool karchivos_quitar(KRuta r, bool* queda, char* err, size_t err_size) {
    *queda = false;
    const char* nombre;
    int carpeta = abrir_padre(r, &nombre, err, err_size);
    if (carpeta < 0) return false;
    int cupo = QUITAR_MAX;
    int hecho = quitar(carpeta, nombre, &cupo, 0);
    if (hecho < 0) ERR("%s", motivo(errno));
    *queda = hecho == 0;
    close(carpeta);
    return hecho >= 0;
}
