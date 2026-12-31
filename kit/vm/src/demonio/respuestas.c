// Lo que se manda a una conexión: una línea de JSON por respuesta.
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/cliente.h"
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#define SALIDA_MAX (4u * 1024 * 1024)

void kconexion_responder(KConexionD* c, const char* json) {
    size_t len = strlen(json);
    if (c->salida_len + len + 1 > SALIDA_MAX) {
        // Un cliente que no lee: se le cierra.
        c->cerrar = true;
        c->salida_len = 0;
        return;
    }
    if (c->salida_cap < c->salida_len + len + 1) {
        size_t cap = c->salida_cap ? c->salida_cap : 4096;
        while (cap < c->salida_len + len + 1) cap *= 2;
        char* s = realloc(c->salida, cap);
        if (!s) return;
        c->salida = s;
        c->salida_cap = cap;
    }
    memcpy(c->salida + c->salida_len, json, len);
    c->salida[c->salida_len + len] = '\n';
    c->salida_len += len + 1;
    kprotocolo_escribir(c);
}

void kresponder_error(KConexionD* c, const char* codigo, const char* fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"version\":%d,\"ok\":false,\"code\":", KPROTOCOLO_VERSION);
    json_put_string(&b, codigo);
    json_buf_puts(&b, ",\"error\":");
    json_put_string(&b, msg);
    krespuesta_enviar(c, &b);
}

void krespuesta_abrir(JsonBuf* b) {
    json_buf_init(b);
    json_buf_printf(b, "{\"version\":%d,\"ok\":true", KPROTOCOLO_VERSION);
}

void krespuesta_enviar(KConexionD* c, JsonBuf* b) {
    json_buf_puts(b, "}");
    if (b->data) kconexion_responder(c, b->data);
    json_buf_free(b);
}

void kresponder_ok(KConexionD* c, const char* extra) {
    JsonBuf b;
    krespuesta_abrir(&b);
    if (extra) json_buf_puts(&b, extra);
    krespuesta_enviar(c, &b);
}

void kresponder_llamada(KConexionD* c, const KLlamada* ll) {
    if (!ll->ok) {
        kresponder_error(c, ll->codigo[0] ? ll->codigo : "error", "%s", ll->error);
        return;
    }
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"value\":");
    json_buf_puts(&b, ll->valor_json ? ll->valor_json : "null");
    krespuesta_enviar(c, &b);
}

void kprotocolo_escribir(KConexionD* c) {
    while (c->salida_len > 0) {
        ssize_t n = send(c->fd, c->salida, c->salida_len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n <= 0) {
            c->cerrar = true;
            c->salida_len = 0;
            return;
        }
        memmove(c->salida, c->salida + n, c->salida_len - (size_t)n);
        c->salida_len -= (size_t)n;
    }
}
