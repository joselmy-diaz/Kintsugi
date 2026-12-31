// Quién pide algo a un módulo (quien.h). Un módulo llamado por otro lleva
// detrás a todos los anteriores: para lo administrativo tienen que poder todos.
#include "quien.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

KQuien* kquien_nuevo(KQuienTipo tipo, const char* nombre, bool todo,
                     const KPermiso* p, size_t n, KQuien* anterior) {
    KQuien* q = calloc(1, sizeof *q + n * sizeof *p);
    if (!q) return NULL;
    q->tipo = tipo;
    snprintf(q->nombre, sizeof q->nombre, "%s", nombre);
    q->todo = todo;
    if (n) memcpy(q->permisos, p, n * sizeof *p);
    q->n = n;
    atomic_init(&q->refs, 1);
    atomic_init(&q->caducado, false);
    q->anterior = anterior ? kquien_compartir(anterior) : NULL;
    return q;
}

KQuien* kquien_compartir(KQuien* q) {
    atomic_fetch_add(&q->refs, 1);
    return q;
}

bool kquien_caducado(const KQuien* q) {
    for (; q; q = q->anterior)
        if (atomic_load(&q->caducado)) return true;
    return false;
}

void kquien_soltar(KQuien* q) {
    while (q && atomic_fetch_sub(&q->refs, 1) == 1) {
        KQuien* anterior = q->anterior;
        free(q);
        q = anterior;
    }
}

const KQuien* kquien_primero(const KQuien* q) {
    while (q && q->anterior) q = q->anterior;
    return q;
}

const KQuien* kquien_sin_permiso(const KQuien* q, const char* permiso, const char* objetivo) {
    for (; q; q = q->anterior)
        if (atomic_load(&q->caducado) || (!q->todo && !kpermiso_cubre(q->permisos, q->n, permiso, objetivo))) return q;
    return NULL;
}

static const char* const TIPOS[] = { "user", "remote", "script" };

void kquien_json(JsonBuf* b, const KQuien* q) {
    json_buf_puts(b, "{\"name\":");
    json_put_string(b, q->nombre);
    json_buf_printf(b, ",\"kind\":\"%s\"", TIPOS[q->tipo]);
    if (q->equipo[0]) {
        json_buf_puts(b, ",\"label\":");
        json_put_string(b, q->equipo);
    }
    json_buf_puts(b, "}");
}

void kquien_texto(const KQuien* q, char* out, size_t size) {
    snprintf(out, size, "%s.%s", TIPOS[q->tipo], q->nombre);
}
