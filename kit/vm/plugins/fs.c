// Plugin fs: leer, escribir y listar archivos desde un script.
//
//   var texto = fs.read("notas.txt");          // el archivo entero, o null
//   for (linea in fs.lines("notas.txt")) { ... }
//   var datos = fs.json("config.json");        // el JSON ya leído, o null
//   fs.write("salida.txt", "hola\n");          // true si se escribió
//   fs.append("registro.txt", "otra línea\n");
//   for (e in fs.list("fotos")) { console.log(e.name, e.size); }
//
//   fs.read(path)               texto, o null si no se puede leer
//   fs.lines(path)              [líneas] sin el salto de línea, o null
//   fs.json(path)               el valor del JSON, o null
//   fs.write(path, value)       true/false; un valor que no es texto se escribe como JSON
//   fs.write(path, value, {mode: 384})
//                               con esos permisos (0600) desde que se crea
//   fs.append(path, value)      igual, al final del archivo
//   fs.read_bytes(path)         [números de 0 a 255], para archivos que no son texto, o null
//   fs.write_bytes(path, bytes) true/false; escribe esa lista de números tal cual
//   fs.read_base64(path, from, size)
//                               sus bytes en base64 (todos, o `size` desde `from`), o null
//   fs.append_base64(path, text) añade al final los bytes de ese base64; true/false
//   fs.copy(from, to)           copia un archivo tal cual (también imágenes)
//   fs.exists(path)             true si existe (archivo o carpeta)
//   fs.is_dir(path)             true si es una carpeta
//   fs.mkdir(path)              crea la carpeta y las de encima (mkdir -p)
//   fs.remove(path)             borra un archivo o una carpeta vacía
//   fs.list(dir = ".", {hidden: false})
//                               [{name, path, dir, size}] ordenado por nombre, o null
//   fs.info, fs.real, fs.rename, fs.temp_dir, fs.remove_all: en fs_manage.c
//   fs.dir()                    la carpeta del script
//   fs.cwd()                    la carpeta desde la que se ejecutó
//
// Las rutas relativas lo son a la carpeta del script, como en charget,
// import: el script encuentra sus archivos lo ejecute
// quien lo ejecute y desde donde sea. "~/" es la carpeta personal. En la shell (sin script), a la carpeta
// actual. fs.list da `path` tal como se escribió (data/x.txt), así que vale
// para volver a pasarlo a fs. No se da a los scripts instalados en el
// demonio: sus permisos (!# permission) no cubren archivos.
// Si algo da null, `kintsugictl -d` muestra por qué.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "fs_internal.h"
#include "logging.h"
#include "utils/base64.h"
#include "utils/json.h"

KFN_PLUGIN_NAME("fs");
KFN_PLUGIN_VERSION("1.0.0");
KFN_PLUGIN_DESC("Read, write and list files");

#define FS_MAX_READ (64u * 1024u * 1024u)   // 64 MB por lectura

// La ruta que se abre: las relativas, desde la carpeta del script.
const char* fs_resolver(KContext* ctx, const char* path, char* out, size_t size) {
    if (!path || path[0] == '/') return path;
    const char* home = path[0] == '~' && (path[1] == '/' || !path[1]) ? getenv("HOME") : NULL;
    if (home && *home) {
        int n = snprintf(out, size, "%s%s", home, path + 1);
        return n > 0 && (size_t)n < size ? out : path;
    }
    return kvm_path(kctx_vm(ctx), path, out, size) ? out : path;
}

// Lee el archivo entero (malloc, terminado en '\0'), o NULL.
static char* leer(KContext* ctx, const char* que, const char* path, size_t* len) {
    if (!path) {
        LOG_ERROR("%s: give the path of a file", que);
        return NULL;
    }
    RUTA(real, path);
    FILE* f = fopen(real, "rb");
    if (!f) {
        LOG_INFO("%s: could not open %s: %s", que, path, strerror(errno));
        return NULL;
    }
    size_t cap = 4096, n = 0;
    char* buf = malloc(cap);
    while (buf) {
        if (n + 1 >= cap) {
            if (cap >= FS_MAX_READ) {
                LOG_ERROR("%s: %s is larger than %u MB", que, path, FS_MAX_READ / (1024u * 1024u));
                free(buf);
                buf = NULL;
                break;
            }
            char* mas = realloc(buf, cap * 2);
            if (!mas) { free(buf); buf = NULL; break; }
            buf = mas;
            cap *= 2;
        }
        size_t r = fread(buf + n, 1, cap - n - 1, f);
        n += r;
        if (r == 0) break;
    }
    bool error = ferror(f);
    fclose(f);
    if (!buf || error) {
        if (error) LOG_INFO("%s: could not read %s", que, path);
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    *len = n;
    return buf;
}

// Los permisos de {mode: 384}, -1 si no se piden, o -2 (y lo dice) si están mal.
static int modo_pedido(KValue options) {
    if (kv_is_null(options)) return -1;
    if (!dc_is_dict(options)) {
        LOG_ERROR("fs.write: the options are an object, like {mode: 384}");
        return -2;
    }
    KValue mode = dc_dict_get(options, "mode");
    if (kv_is_null(mode)) return -1;
    double n = kv_is_number(mode) ? kv_to_number(mode) : -1;
    if (!(n >= 0 && n <= 0777) || n != (int)n) {
        LOG_ERROR("fs.write: mode is a whole number from 0 to 511 (384 is 0600: only you)");
        return -2;
    }
    return (int)n;
}

// Abre para reemplazar con esos permisos: en uno que ya existía se ponen antes
// de vaciarlo y escribir, así lo nuevo nunca está más abierto.
static FILE* abrir_con_modo(const char* path, mode_t mode) {
    // O_NONBLOCK: una tubería sin lector no deja el programa parado.
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | O_NONBLOCK, mode);
    if (fd < 0) return NULL;
    struct stat st;
    FILE* f = NULL;
    if (fstat(fd, &st) == 0) {
        if (!S_ISREG(st.st_mode)) errno = EINVAL;
        else if (fchmod(fd, mode) == 0 && ftruncate(fd, 0) == 0) f = fdopen(fd, "wb");
    }
    if (!f) {
        int error = errno;
        close(fd);
        errno = error;
    }
    return f;
}

static bool escribir(KContext* ctx, KValue args, const char* que, const char* modo, int permisos) {
    if (!kfn_outside_daemon(ctx, que)) return false;
    const char* path = kfn_text(args, 0);
    if (!path) {
        LOG_ERROR("%s: give the path of a file", que);
        return false;
    }
    KValue v = kfn_arg(args, 1);
    JsonBuf b;
    json_buf_init(&b);
    const char* data;
    size_t len;
    if (dc_is_string(v)) {
        data = dc_string_chars(v);
        len = dc_string_len(v);   // no strlen: puede llevar bytes 0
    } else {
        json_write(&b, v);
        data = b.data ? b.data : "";
        len = b.len;
    }
    RUTA(real, path);
    FILE* f = permisos >= 0 ? abrir_con_modo(real, (mode_t)permisos) : fopen(real, modo);
    bool ok = f && fwrite(data, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) LOG_INFO("%s: could not write %s: %s", que, path, strerror(errno));
    json_buf_free(&b);
    return ok;
}

// ---------------------------------------------------------------- leer

KFN_ARGS(fs_read) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_read) { return "Read a whole text file (null if it cannot be read)"; }
KFN_FUN(fs_read) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.read")) return KV_NULL;
    size_t len;
    char* text = leer(ctx, "fs.read", kfn_text(args, 0), &len);
    if (!text) return KV_NULL;
    KValue s = dc_string_new_len(text, len);
    free(text);
    return s;
}

KFN_ARGS(fs_lines) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_lines) { return "Lines of a text file, without the line break (null if it cannot be read)"; }
KFN_FUN(fs_lines) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.lines")) return KV_NULL;
    size_t len;
    char* text = leer(ctx, "fs.lines", kfn_text(args, 0), &len);
    if (!text) return KV_NULL;
    KValue lines = dc_array_new(16);
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i < len && text[i] != '\n') continue;
        if (i == len && start == len) break;   // sin línea vacía tras el último salto
        size_t end = i;
        if (end > start && text[end - 1] == '\r') end--;
        KValue line = dc_string_new_len(text + start, end - start);
        dc_array_push(lines, line);
        dc_release(line);
        start = i + 1;
    }
    free(text);
    return lines;
}

KFN_ARGS(fs_json) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_json) { return "Read a JSON file and give its value (null if it cannot be read or parsed)"; }
KFN_FUN(fs_json) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.json")) return KV_NULL;
    const char* path = kfn_text(args, 0);
    size_t len;
    char* text = leer(ctx, "fs.json", path, &len);
    if (!text) return KV_NULL;
    KValue v = KV_NULL;
    char err[256];
    if (!json_parse(text, len, &v, err, sizeof err)) LOG_INFO("fs.json: %s is not valid JSON: %s", path, err);
    free(text);
    return v;
}

KFN_ARGS(fs_read_bytes) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_read_bytes) { return "Read a file that is not text: a list of numbers from 0 to 255 (null if it cannot be read)"; }
KFN_FUN(fs_read_bytes) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.read_bytes")) return KV_NULL;
    size_t len;
    char* data = leer(ctx, "fs.read_bytes", kfn_text(args, 0), &len);
    if (!data) return KV_NULL;
    KValue bytes = dc_array_new(len ? len : 1);
    for (size_t i = 0; i < len; i++) dc_array_push(bytes, kv_int((unsigned char)data[i]));
    free(data);
    return bytes;
}

// ---------------------------------------------------------------- escribir

KFN_ARGS(fs_write) {
    Args* a = argsNew(3);
    argAdd(a, "path", ARG_STR, KV_NULL);
    argAdd(a, "value", ARG_ANY, KV_NULL);
    argAdd(a, "options", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(fs_write) { return "Write a file (replaces it); a value that is not text is written as JSON ({mode: 384}: its permissions)"; }
KFN_FUN(fs_write) {
    (void)self;
    int permisos = modo_pedido(kfn_arg(args, 2));
    return kv_bool(permisos != -2 && escribir(ctx, args, "fs.write", "wb", permisos));
}

KFN_ARGS(fs_append) {
    Args* a = argsNew(2);
    argAdd(a, "path", ARG_STR, KV_NULL);
    argAdd(a, "value", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(fs_append) { return "Add to the end of a file (creates it if it does not exist)"; }
KFN_FUN(fs_append) {
    (void)self;
    return kv_bool(escribir(ctx, args, "fs.append", "ab", -1));
}

KFN_ARGS(fs_write_bytes) {
    Args* a = argsNew(2);
    argAdd(a, "path", ARG_STR, KV_NULL);
    argAdd(a, "bytes", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(fs_write_bytes) { return "Write a list of numbers from 0 to 255 as they are (replaces the file); true if it could"; }
KFN_FUN(fs_write_bytes) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.write_bytes")) return KV_FALSE;
    const char* path = kfn_text(args, 0);
    KValue bytes = kfn_arg(args, 1);
    if (!path || !dc_is_array(bytes)) {
        LOG_ERROR("fs.write_bytes: give the path of a file and a list of numbers from 0 to 255");
        return KV_FALSE;
    }
    // Se comprueba todo antes de abrir: una lista mala no vacía el archivo.
    uint32_t len = dc_array_len(bytes);
    unsigned char* data = malloc(len ? len : 1);
    if (!data) return KV_FALSE;
    for (uint32_t i = 0; i < len; i++) {
        KValue v = dc_array_get(bytes, i);
        double n = kv_is_number(v) ? kv_to_number(v) : -1;
        if (!(n >= 0 && n <= 255) || n != (int)n) {
            LOG_ERROR("fs.write_bytes: element %u is not a whole number from 0 to 255", i);
            free(data);
            return KV_FALSE;
        }
        data[i] = (unsigned char)n;
    }
    RUTA(real, path);
    FILE* f = fopen(real, "wb");
    bool ok = f && fwrite(data, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) LOG_INFO("fs.write_bytes: could not write %s: %s", path, strerror(errno));
    free(data);
    return kv_bool(ok);
}

// Para mandar un archivo por trozos (una llamada a un módulo tiene un tope).
KFN_ARGS(fs_read_base64) {
    Args* a = argsNew(3);
    argAdd(a, "path", ARG_STR, KV_NULL);
    argAdd(a, "from", ARG_NUM, KV_NULL);
    argAdd(a, "size", ARG_NUM, KV_NULL);
    return a;
}
KFN_DESC(fs_read_base64) { return "The bytes of a file, or size of them after from, in base64 (null if it cannot be read)"; }
KFN_FUN(fs_read_base64) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.read_base64")) return KV_NULL;
    const char* path = kfn_text(args, 0);
    KValue from = kfn_arg(args, 1), size = kfn_arg(args, 2);
    double start = kv_is_number(from) ? kv_to_number(from) : 0, count = kv_is_number(size) ? kv_to_number(size) : FS_MAX_READ;
    if (!path || !(start >= 0 && start < 9e15) || !(count >= 0)) {
        LOG_ERROR("fs.read_base64: give the path of a file, and from and size as 0 or more");
        return KV_NULL;
    }
    RUTA(real, path);
    FILE* f = fopen(real, "rb");
    struct stat st;
    if (!f || fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        LOG_INFO("fs.read_base64: could not open %s", path);
        if (f) fclose(f);
        return KV_NULL;
    }
    double left = (double)st.st_size - start;
    if (!kv_is_number(size) && left > FS_MAX_READ) {
        LOG_ERROR("fs.read_base64: %s is larger than %u MB: read it in parts (from, size)", path, FS_MAX_READ / (1024u * 1024u));
        fclose(f);
        return KV_NULL;
    }
    if (count > FS_MAX_READ) count = FS_MAX_READ;
    size_t want = left > 0 ? (size_t)(count < left ? count : left) : 0;
    char* data = malloc(want + 1);
    size_t n = data && fseeko(f, (off_t)start, SEEK_SET) == 0 ? fread(data, 1, want, f) : 0;
    fclose(f);
    char* text = data ? base64_encode(data, n) : NULL;
    free(data);
    KValue r = text ? dc_string_new(text) : KV_NULL;
    free(text);
    return r;
}

KFN_ARGS(fs_append_base64) {
    Args* a = argsNew(2);
    argAdd(a, "path", ARG_STR, KV_NULL);
    argAdd(a, "text", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_append_base64) { return "Add the bytes of a base64 text to the end of a file (creates it if it does not exist)"; }
KFN_FUN(fs_append_base64) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.append_base64")) return KV_FALSE;
    const char *path = kfn_text(args, 0), *text = kfn_text(args, 1);
    size_t len = 0;
    char* data = path && text ? base64_decode(text, &len) : NULL;
    if (!data) {
        LOG_ERROR("fs.append_base64: give the path of a file and a base64 text");
        return KV_FALSE;
    }
    RUTA(real, path);
    FILE* f = fopen(real, "ab");
    bool ok = f && fwrite(data, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) LOG_INFO("fs.append_base64: could not write %s: %s", path, strerror(errno));
    free(data);
    return kv_bool(ok);
}

KFN_ARGS(fs_copy) {
    Args* a = argsNew(2);
    argAdd(a, "from", ARG_STR, KV_NULL);
    argAdd(a, "to", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_copy) { return "Copy a file byte by byte, images too (replaces the destination); true if it could"; }
KFN_FUN(fs_copy) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.copy")) return KV_FALSE;
    const char* to = kfn_text(args, 1);
    if (!to || !*to) {
        LOG_ERROR("fs.copy: give the path of the file and of its copy");
        return KV_FALSE;
    }
    const char* from = kfn_text(args, 0);
    if (!from || !*from) {
        LOG_ERROR("fs.copy: give the path of the file and of its copy");
        return KV_FALSE;
    }
    RUTA(source, from);
    RUTA(target, to);
    struct stat a, b;
    FILE* in = fopen(source, "rb");
    if (!in || fstat(fileno(in), &a) != 0 || !S_ISREG(a.st_mode)) {
        LOG_INFO("fs.copy: %s is not a file that can be read", from);
        if (in) fclose(in);
        return KV_FALSE;
    }
    // Sobre sí mismo: abrirlo para escribir lo vaciaría.
    if (stat(target, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino) {
        fclose(in);
        return KV_TRUE;
    }
    FILE* out = fopen(target, "wb");
    bool ok = out != NULL;
    char chunk[16384];
    for (size_t n; ok && (n = fread(chunk, 1, sizeof chunk, in)) > 0;) ok = fwrite(chunk, 1, n, out) == n;
    if (ferror(in)) ok = false;
    fclose(in);
    if (out && fclose(out) != 0) ok = false;
    if (!ok) LOG_INFO("fs.copy: could not copy %s to %s: %s", from, to, strerror(errno));
    return kv_bool(ok);
}

// ---------------------------------------------------------------- carpetas

KFN_ARGS(fs_exists) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_exists) { return "true if the file or folder exists"; }
KFN_FUN(fs_exists) {
    (void)self;
    RUTA(path, kfn_text(args, 0));
    struct stat st;
    return kv_bool(kfn_outside_daemon(ctx, "fs.exists") && path && stat(path, &st) == 0);
}

KFN_ARGS(fs_is_dir) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_is_dir) { return "true if the path is a folder"; }
KFN_FUN(fs_is_dir) {
    (void)self;
    RUTA(path, kfn_text(args, 0));
    struct stat st;
    return kv_bool(kfn_outside_daemon(ctx, "fs.is_dir") && path && stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

KFN_ARGS(fs_mkdir) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_mkdir) { return "Create a folder and the ones it is in (like mkdir -p); true if it exists at the end"; }
KFN_FUN(fs_mkdir) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.mkdir")) return KV_FALSE;
    const char* dado = kfn_text(args, 0);
    if (!dado || !*dado) {
        LOG_ERROR("fs.mkdir: give the path of a folder");
        return KV_FALSE;
    }
    RUTA(path, dado);
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof tmp, "%s", path) >= (int)sizeof tmp) return KV_FALSE;
    for (char* p = tmp + 1; ; p++) {
        bool fin = *p == '\0';
        if (*p != '/' && !fin) continue;
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
            LOG_INFO("fs.mkdir: could not create %s: %s", tmp, strerror(errno));
            return KV_FALSE;
        }
        if (fin) break;
        *p = '/';
    }
    struct stat st;
    return kv_bool(stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}

KFN_ARGS(fs_remove) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(fs_remove) { return "Delete a file or an empty folder; true if it no longer exists"; }
KFN_FUN(fs_remove) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.remove")) return KV_FALSE;
    const char* dado = kfn_text(args, 0);
    if (!dado || !*dado) {
        LOG_ERROR("fs.remove: give the path of a file");
        return KV_FALSE;
    }
    RUTA(path, dado);
    if (remove(path) != 0 && errno != ENOENT) {
        LOG_INFO("fs.remove: could not delete %s: %s", dado, strerror(errno));
        return KV_FALSE;
    }
    return KV_TRUE;
}

static int por_nombre(const void* a, const void* b) {
    return strcmp(*(char* const*)a, *(char* const*)b);
}

KFN_ARGS(fs_list) {
    Args* a = argsNew(2);
    argAdd(a, "dir", ARG_STR, dc_string_new("."));
    argAdd(a, "options", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(fs_list) {
    return "Entries of a folder: [{name, path, dir, size}] sorted by name ({hidden: true} also lists dot files)";
}
KFN_FUN(fs_list) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "fs.list")) return KV_NULL;
    const char* dir = kfn_text(args, 0);
    if (!dir) dir = ".";
    KValue opciones = kfn_arg(args, 1);
    bool ocultos = dc_is_dict(opciones) && kv_is_true(dc_dict_get(opciones, "hidden"));
    RUTA(real, dir);
    DIR* d = opendir(real);
    if (!d) {
        LOG_INFO("fs.list: could not open the folder %s: %s", dir, strerror(errno));
        return KV_NULL;
    }
    size_t n = 0, cap = 32;
    char** nombres = malloc(cap * sizeof *nombres);
    struct dirent* e;
    while (nombres && (e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (!ocultos && e->d_name[0] == '.') continue;
        if (n == cap) {
            char** mas = realloc(nombres, cap * 2 * sizeof *nombres);
            if (!mas) break;
            nombres = mas;
            cap *= 2;
        }
        nombres[n++] = strdup(e->d_name);
    }
    closedir(d);
    if (!nombres) return KV_NULL;
    qsort(nombres, n, sizeof *nombres, por_nombre);

    KValue lista = dc_array_new((uint32_t)n);
    bool raiz = strcmp(dir, "/") == 0;
    for (size_t i = 0; i < n; i++) {
        char* ruta = NULL;   // como se escribió: vale para volver a pasarlo a fs
        if (asprintf(&ruta, "%s%s%s", raiz ? "" : dir, "/", nombres[i]) < 0) ruta = NULL;
        char* abierta = NULL;   // la que se mira en el disco
        if (asprintf(&abierta, "%s/%s", real, nombres[i]) < 0) abierta = NULL;
        struct stat st;
        bool hay = abierta && stat(abierta, &st) == 0;
        free(abierta);
        KValue entrada = dc_tree_new();
        kfn_put(entrada, "name", dc_string_new(nombres[i]));
        kfn_put(entrada, "path", dc_string_new(ruta ? ruta : nombres[i]));
        dc_dict_put(entrada, "dir", kv_bool(hay && S_ISDIR(st.st_mode)));
        dc_dict_put(entrada, "size", kv_int(hay && S_ISREG(st.st_mode) ? (int64_t)st.st_size : 0));
        dc_array_push(lista, entrada);
        dc_release(entrada);
        free(ruta);
        free(nombres[i]);
    }
    free(nombres);
    return lista;
}

KFN_DESC(fs_dir) { return "The folder of the script (relative paths start here)"; }
KFN_FUN(fs_dir) {
    (void)args; (void)self;
    if (!kfn_outside_daemon(ctx, "fs.dir")) return KV_NULL;
    const char* script = kvm_script_path(kctx_vm(ctx));
    const char* slash = script ? strrchr(script, '/') : NULL;
    if (!slash) {
        char buf[PATH_MAX];
        return getcwd(buf, sizeof buf) ? dc_string_new(buf) : KV_NULL;
    }
    return dc_string_new_len(script, slash == script ? 1 : (size_t)(slash - script));
}

KFN_DESC(fs_cwd) { return "The current folder (where the program was started)"; }
KFN_FUN(fs_cwd) {
    (void)args; (void)self;
    if (!kfn_outside_daemon(ctx, "fs.cwd")) return KV_NULL;
    char buf[PATH_MAX];
    return getcwd(buf, sizeof buf) ? dc_string_new(buf) : KV_NULL;
}
