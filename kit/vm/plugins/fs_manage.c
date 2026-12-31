// Plugin fs, segunda parte: datos de un archivo, mover y carpetas enteras.
//
//   fs.info(path)            {size, modified, dir, link, mode}, o null
//   fs.real(path)            la ruta sin enlaces, o null
//   fs.rename(from, to)      mover o cambiar de nombre, de una vez; true/false
//   fs.temp_dir(prefix)      una carpeta nueva que solo ve el usuario, o null
//   fs.remove_all(path)      borra una carpeta con todo; true si ya no existe
//
// Un argumento mal escrito: null y un mensaje.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "fs_internal.h"
#include "kintsugi_vm_api.h"
#include "logging.h"

#define ABRIR_CARPETA (O_RDONLY | O_DIRECTORY | O_CLOEXEC)

// La ruta del argumento i, o NULL si no es un texto, está vacía o lleva un byte 0.
static const char* ruta_dada(KValue args, uint32_t i) {
    const char* path = kfn_text(args, i);
    return path && *path && strlen(path) == dc_string_len(kfn_arg(args, i)) ? path : NULL;
}

// ---------------------------------------------------------------- mirar

// Un módulo limitado a sus carpetas (ctl/src/confine.c). Landlock no cubre stat ni
// realpath: sin esto sabría el tamaño, la fecha y las rutas de lo de fuera.
static bool limitado(void) { return getenv("KINTSUGI_ONLY_PLUGINS") != NULL; }

// Los datos de `real` (sin seguirlo si es un enlace) solo si se puede leer su
// carpeta, o ella misma si lo es: eso sí lo decide Landlock.
static bool mirar_dentro(const char* real, struct stat* st) {
    int fd = open(real, ABRIR_CARPETA | O_NOFOLLOW);
    if (fd >= 0) {
        bool ok = fstat(fd, st) == 0;
        close(fd);
        return ok;
    }
    const char* slash = strrchr(real, '/');
    if (!slash || !slash[1]) return false;
    char dir[PATH_MAX];
    if (snprintf(dir, sizeof dir, "%.*s", slash == real ? 1 : (int)(slash - real), real) >= (int)sizeof dir) return false;
    fd = open(dir, ABRIR_CARPETA);
    if (fd < 0) return false;
    bool ok = fstatat(fd, slash + 1, st, AT_SYMLINK_NOFOLLOW) == 0;
    close(fd);
    return ok;
}

// El propio archivo o enlace: su carpeta sin enlaces y su nombre.
static bool mirar_enlace(const char* path, struct stat* st) {
    const char* slash = strrchr(path, '/');
    const char* name = slash ? slash + 1 : path;
    if (!*name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    char dir[PATH_MAX], real[PATH_MAX], full[PATH_MAX];
    int n = !slash ? snprintf(dir, sizeof dir, ".") : snprintf(dir, sizeof dir, "%.*s", slash == path ? 1 : (int)(slash - path), path);
    if (n >= (int)sizeof dir || !realpath(dir, real)) return false;
    if (snprintf(full, sizeof full, "%s/%s", strcmp(real, "/") == 0 ? "" : real, name) >= (int)sizeof full) return false;
    return mirar_dentro(full, st);
}

KFN_ARGS(fs_info) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_info) {
    return "{size, modified, dir, link, mode} of a file or folder (null if it does not exist); modified is a text with nanoseconds";
}
KFN_FUN(fs_info) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.info")) return KV_NULL;
    const char* dado = ruta_dada(args, 0);
    if (!dado) {
        LOG_ERROR("fs.info: give the path of a file or folder");
        return KV_NULL;
    }
    RUTA(path, dado);
    struct stat st, own;
    char real[PATH_MAX];
    bool dentro = limitado();
    bool link = (dentro ? mirar_enlace(path, &own) : lstat(path, &own) == 0) && S_ISLNK(own.st_mode);
    errno = 0;
    bool ok = dentro ? realpath(path, real) && mirar_dentro(real, &st) : stat(path, &st) == 0;
    // Un enlace roto, o que sale de las carpetas de un módulo: los datos del enlace.
    if (!ok && link) st = own;
    else if (!ok) {
        LOG_INFO("fs.info: could not read %s: %s", dado, strerror(errno ? errno : EACCES));
        return KV_NULL;
    }
    char modified[48];
    snprintf(modified, sizeof modified, "%lld.%09ld", (long long)st.st_mtim.tv_sec, (long)st.st_mtim.tv_nsec);
    KValue info = dc_tree_new();
    KValue text = dc_string_new(modified);
    dc_dict_put(info, "size", kv_int(S_ISREG(st.st_mode) ? (int64_t)st.st_size : 0));
    dc_dict_put(info, "modified", text);
    dc_release(text);
    dc_dict_put(info, "dir", kv_bool(S_ISDIR(st.st_mode)));
    dc_dict_put(info, "link", kv_bool(link));
    dc_dict_put(info, "mode", kv_int(st.st_mode & 07777));
    return info;
}

KFN_ARGS(fs_real) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_real) { return "The absolute path without links, . or .. (null if it does not exist)"; }
KFN_FUN(fs_real) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.real")) return KV_NULL;
    const char* dado = ruta_dada(args, 0);
    if (!dado) {
        LOG_ERROR("fs.real: give the path of a file or folder");
        return KV_NULL;
    }
    RUTA(path, dado);
    char real[PATH_MAX];
    struct stat st;
    errno = 0;
    if (!realpath(path, real) || (limitado() && !mirar_dentro(real, &st))) {
        LOG_INFO("fs.real: could not find %s: %s", dado, strerror(errno ? errno : EACCES));
        return KV_NULL;
    }
    return dc_string_new(real);
}

// ---------------------------------------------------------------- mover y crear

KFN_ARGS(fs_rename) {
    Args* a = argsNew(2);
    argAdd(a, "from", ARG_STR, KV_NULL);
    argAdd(a, "to", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_rename) { return "Move or rename a file or folder in one step (replaces a file); false if it could not, also between disks"; }
KFN_FUN(fs_rename) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.rename")) return KV_NULL;
    const char *from = ruta_dada(args, 0), *to = ruta_dada(args, 1);
    if (!from || !to) {
        LOG_ERROR("fs.rename: %s is not a path: give the path of the file and the new one", from ? "to" : "from");
        return KV_NULL;
    }
    RUTA(source, from);
    RUTA(target, to);
    if (rename(source, target) == 0) return KV_TRUE;
    LOG_INFO("fs.rename: could not move %s to %s: %s", from, to,
             errno == EXDEV ? "they are in different file systems (use fs.copy)" : strerror(errno));
    return KV_FALSE;
}

KFN_ARGS(fs_temp_dir) {
    Args* a = argsNew(1);
    argAdd(a, "prefix", ARG_STR, dc_string_new("kintsugi-"));
    return a;
}
KFN_DESC(fs_temp_dir) { return "Create an empty folder that only you can open, in $TMPDIR or /tmp, and give its path (null if it could not)"; }
KFN_FUN(fs_temp_dir) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.temp_dir")) return KV_NULL;
    KValue dado = kfn_arg(args, 0);
    const char* prefix = kv_is_null(dado) ? "kintsugi-" : kfn_text(args, 0);
    if (!prefix || strchr(prefix, '/') || (dc_is_string(dado) && strlen(prefix) != dc_string_len(dado))) {
        LOG_ERROR("fs.temp_dir: prefix is the start of its name, without \"/\"");
        return KV_NULL;
    }
    const char* base = getenv("TMPDIR");
    if (!base || base[0] != '/') base = "/tmp";
    char path[PATH_MAX];
    size_t len = strlen(base);
    while (len > 0 && base[len - 1] == '/') len--;
    if (snprintf(path, sizeof path, "%.*s/%sXXXXXX", (int)len, base, prefix) >= (int)sizeof path) errno = ENAMETOOLONG;
    else if (mkdtemp(path)) return dc_string_new(path);
    LOG_INFO("fs.temp_dir: could not create a folder in %s: %s", base, strerror(errno));
    return KV_NULL;
}

// ---------------------------------------------------------------- borrar entera

// ¿Es `st` una de las carpetas (o enlaces) por las que se llega a `path`, o ella?
static bool en_el_camino(const char* path, const struct stat* st) {
    char part[PATH_MAX];
    size_t len = strlen(path);
    if (path[0] != '/' || len >= sizeof part) return false;
    memcpy(part, path, len + 1);
    for (size_t i = 1; i <= len; i++) {
        if (part[i] != '/' && part[i] != '\0') continue;
        char saved = part[i];
        part[i] = '\0';
        struct stat at;
        if (lstat(part, &at) == 0 && at.st_dev == st->st_dev && at.st_ino == st->st_ino) return true;
        part[i] = saved;
    }
    return false;
}

// "/", la carpeta personal (también la del sistema si HOME dice otra) y las que la contienen.
static bool intocable(const struct stat* st) {
    struct stat root;
    if (lstat("/", &root) == 0 && root.st_dev == st->st_dev && root.st_ino == st->st_ino) return true;
    char text[4096];
    struct passwd user, *found = NULL;
    if (getpwuid_r(getuid(), &user, text, sizeof text, &found) != 0) found = NULL;
    const char* homes[] = { getenv("HOME"), found ? found->pw_dir : NULL };
    for (size_t i = 0; i < 2; i++) {
        char real[PATH_MAX];
        if (!homes[i] || !*homes[i]) continue;
        if (en_el_camino(homes[i], st) || (realpath(homes[i], real) && en_el_camino(real, st))) return true;
    }
    return false;
}

typedef struct { dev_t dev; ino_t ino; char* name; } Nivel;

static bool bajar(Nivel** pila, size_t* n, size_t* cap, const struct stat* st, const char* name) {
    if (*n == *cap) {
        size_t mas = *cap ? *cap * 2 : 16;
        Nivel* p = realloc(*pila, mas * sizeof *p);
        if (!p) return false;
        *pila = p;
        *cap = mas;
    }
    char* copy = strdup(name);
    if (!copy) return false;
    (*pila)[(*n)++] = (Nivel){ st->st_dev, st->st_ino, copy };
    return true;
}

static DIR* abrir(int fd) {
    DIR* d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d && fd >= 0) close(fd);
    return d;
}

// Vacía la carpeta abierta en `fd` (la cierra). Nunca por una ruta: cada paso parte
// de una carpeta ya abierta y no sigue enlaces, así que cambiar algo mientras tanto no
// la saca de ahí. Una sola abierta a la vez: no importa lo hondo que sea. Al subir por
// ".." se comprueba que es la de antes. Se para en lo primero que no puede (errno).
static bool vaciar(int fd, const struct stat* top) {
    Nivel* pila = NULL;
    size_t n = 0, cap = 0;
    DIR* d = abrir(fd);
    bool ok = d && bajar(&pila, &n, &cap, top, "");
    int error = errno;
    while (ok) {
        bool borrado = false, dentro = false;
        struct dirent* e;
        while (ok && !dentro && (errno = 0, e = readdir(d))) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            int at = dirfd(d), sub = -1;
            bool quizas = e->d_type == DT_DIR || e->d_type == DT_UNKNOWN;
            if (quizas) sub = openat(at, e->d_name, ABRIR_CARPETA | O_NOFOLLOW);
            if (sub < 0) {
                bool archivo = !quizas || errno == ENOTDIR || errno == ELOOP;
                // Una carpeta que no se puede leer aún se puede borrar si está vacía.
                int abierta = errno;
                if (unlinkat(at, e->d_name, archivo ? 0 : AT_REMOVEDIR) == 0) borrado = true;
                else if (errno != ENOENT) {
                    ok = false;
                    error = archivo ? errno : abierta;
                }
                continue;
            }
            struct stat st;
            // Otro disco montado dentro no se toca.
            if (fstat(sub, &st) != 0 || (st.st_dev != top->st_dev && (errno = EXDEV)) || !bajar(&pila, &n, &cap, &st, e->d_name)) {
                error = errno;
                close(sub);
                ok = false;
                continue;
            }
            closedir(d);
            d = abrir(sub);
            if (!d) { error = errno; ok = false; }
            dentro = true;
        }
        if (!ok || dentro) continue;
        if (errno != 0) { error = errno; ok = false; continue; }
        // Al borrar mientras se lee, algún nombre puede no salir: otra vuelta.
        if (borrado) { rewinddir(d); continue; }
        if (n == 1) break;
        int up = openat(dirfd(d), "..", ABRIR_CARPETA);
        error = errno;
        closedir(d);
        d = NULL;
        struct stat st;
        ok = up >= 0 && fstat(up, &st) == 0;
        if (ok && (st.st_dev != pila[n - 2].dev || st.st_ino != pila[n - 2].ino)) {   // la han movido
            ok = false;
            error = EBUSY;
        }
        if (ok && unlinkat(up, pila[n - 1].name, AT_REMOVEDIR) != 0 && errno != ENOENT) {
            ok = false;
            error = errno;
        }
        if (!ok) {
            if (up >= 0) close(up);
            continue;
        }
        free(pila[--n].name);
        d = abrir(up);
        if (!d) { error = errno; ok = false; }
    }
    if (d) closedir(d);
    while (n > 0) free(pila[--n].name);
    free(pila);
    errno = error;
    return ok;
}

// Borra `name` de la carpeta `base`: true si ya no está; si no, errno.
static bool borrar_todo(int base, const char* name, const struct stat* st) {
    if (!S_ISDIR(st->st_mode)) return unlinkat(base, name, 0) == 0 || errno == ENOENT;
    struct stat above, opened;
    if (fstat(base, &above) != 0) return false;
    if (above.st_dev != st->st_dev) {   // un disco montado: se vaciaría sin poder quitarla
        errno = EXDEV;
        return false;
    }
    int fd = openat(base, name, ABRIR_CARPETA | O_NOFOLLOW);
    if (fd < 0) {
        int error = errno;
        if (unlinkat(base, name, AT_REMOVEDIR) == 0) return true;
        errno = error;
        return false;
    }
    if (fstat(fd, &opened) != 0 || opened.st_dev != st->st_dev || opened.st_ino != st->st_ino) {
        close(fd);
        errno = EBUSY;   // la han cambiado por otra después de comprobarla
        return false;
    }
    return vaciar(fd, st) && (unlinkat(base, name, AT_REMOVEDIR) == 0 || errno == ENOENT);
}

KFN_ARGS(fs_remove_all) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_remove_all) { return "Delete a folder and everything in it (a link is deleted, not what it points to); true if it no longer exists"; }
KFN_FUN(fs_remove_all) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.remove_all")) return KV_NULL;
    const char* dado = ruta_dada(args, 0);
    if (!dado) {
        LOG_ERROR("fs.remove_all: give the path of a folder");
        return KV_NULL;
    }
    RUTA(resolved, dado);
    char path[PATH_MAX];
    size_t len = strlen(resolved);
    if (len >= sizeof path) {
        LOG_INFO("fs.remove_all: could not delete %s: %s", dado, strerror(ENAMETOOLONG));
        return KV_FALSE;
    }
    memcpy(path, resolved, len + 1);
    while (len > 0 && path[len - 1] == '/') path[--len] = '\0';   // "enlace/" sería a donde apunta
    char* slash = strrchr(path, '/');
    const char* name = slash ? slash + 1 : path;
    if (!*name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        LOG_ERROR("fs.remove_all: will not delete \"%s\": give the folder by its name", dado);
        return KV_NULL;
    }
    if (slash) *slash = '\0';
    int base = open(!slash ? "." : slash == path ? "/" : path, O_PATH | O_DIRECTORY | O_CLOEXEC);
    struct stat st;
    KValue result = KV_TRUE;
    if (base < 0 || fstatat(base, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno != ENOENT) result = KV_FALSE;
    } else if (intocable(&st)) {
        LOG_ERROR("fs.remove_all: will not delete \"%s\": your home folder is there", dado);
        close(base);
        return KV_NULL;
    } else if (!borrar_todo(base, name, &st)) result = KV_FALSE;
    if (!kv_is_true(result))
        LOG_INFO("fs.remove_all: could not delete all of %s: %s", dado, errno == EXDEV ? "another file system is mounted there" : strerror(errno));
    if (base >= 0) close(base);
    return result;
}
