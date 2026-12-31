// open_file(path): lee un archivo sin bloquear la VM. El servicio de esperas
// revisa el waiter cuando el descriptor tiene datos (poll); el resultado es
// el contenido del archivo (o null si no se pudo leer: el error va al log).
#include "waiter_file.h"
#include "waiter_easy.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "logging.h"

#define FILE_CHUNK      65536
#define FILE_MAX_BYTES  (64u * 1024u * 1024u)   // como mucho 64 MiB

BEGIN_WAITER_CONTEXT(FileReader)
    char   path[512];
    int    fd;
    char*  data;
    size_t len, cap;
END_WAITER_CONTEXT(FileReader)

static void file_fail(FileReaderContext* ctx, const char* what) {
    LOG_ERROR("open_file: %s '%s': %s", what, ctx->path, strerror(errno));
    WAITER_SET_ERROR(ctx);
}

// Lee lo que haya (un trozo por revisión: el servicio no se queda con un
// archivo grande mientras otros esperan).
WAITER_CHECK(FileReader) {
    if (WAITER_IS_READY(ctx) || WAITER_HAS_ERROR(ctx)) return true;
    if (ctx->len + FILE_CHUNK + 1 > ctx->cap) {
        size_t cap = ctx->cap ? ctx->cap * 2 : FILE_CHUNK + 1;
        while (cap < ctx->len + FILE_CHUNK + 1) cap *= 2;
        char* grown = cap <= FILE_MAX_BYTES + FILE_CHUNK + 1 ? realloc(ctx->data, cap) : NULL;
        if (!grown) {
            errno = EFBIG;
            file_fail(ctx, "cannot read");
            return true;
        }
        ctx->data = grown;
        ctx->cap = cap;
    }
    ssize_t n = read(ctx->fd, ctx->data + ctx->len, FILE_CHUNK);
    if (n > 0) {
        ctx->len += (size_t)n;
        return false;   // seguir: el descriptor sigue listo
    }
    if (n == 0) {
        WAITER_SET_READY(ctx);
        return true;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return false;
    file_fail(ctx, "cannot read");
    return true;
}

WAITER_COMPLETE(FileReader) {
    if (WAITER_HAS_ERROR(ctx)) return KV_NULL;
    return dc_string_new_len(ctx->data ? ctx->data : "", ctx->len);
}

WAITER_CLEANUP(FileReader) {
    if (ctx->fd >= 0) close(ctx->fd);
    free(ctx->data);
}

KValue main_open_file_start(struct VM* vm, const char* path) {
    if (!path || !*path) {
        LOG_ERROR("open_file: a file path is required");
        return KV_NULL;
    }
    FileReaderContext* ctx = WAITER_NEW_CONTEXT(FileReader);
    if (!ctx) return KV_NULL;
    snprintf(ctx->path, sizeof(ctx->path), "%s", path);
    ctx->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (ctx->fd < 0) file_fail(ctx, "cannot open");   // el waiter termina en seguida (null)
    // El waiter se queda el contexto (y el fd): su cleanup los libera.
    return waiter_start_fd(vm, WAITER_SPEC(FileReader, ctx, "file"), ctx->fd);
}
