// daemon.files: los archivos de las carpetas compartidas (access.json, `shares`), para los módulos.
//
// Hace falta que la carpeta esté compartida y que puedan shares.read o shares.write sobre esa ruta el
// script y todos los que lo llaman. Lo que toca el disco, sin salirse de la carpeta, es archivos.c.
#include "puente_interno.h"
#include "protocolo.h"
#include "demonio/acceso.h"
#include "demonio/archivos.h"
#include "utils/base64.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

typedef struct {
    KCompartida compartida;
    char        ruta[PATH_MAX];   // entera, para los permisos y el registro
} Sitio;

static KRuta en(const Sitio* s) {
    const char* rel = s->ruta + strlen(s->compartida.carpeta);
    return (KRuta){ s->compartida.carpeta, *rel == '/' ? rel + 1 : rel, s->compartida.ocultos };
}

// La ruta de un campo del encargo, si está compartida y pueden. Una que no está compartida se niega
// igual que una sin permiso: no se dice si existe.
static bool sitio(const Copia* c, KValue encargo, const char* campo, bool cambiar, Sitio* s, char* err, size_t err_size) {
    const char* ruta = json_get_string(encargo, campo);
    if (!ruta || ruta[0] != '/' || strlen(ruta) >= sizeof s->ruta || strstr(ruta, "//") || strstr(ruta, "/../") ||
        strstr(ruta, "/./")) {
        ERR("%s is not a path", campo);
        return false;
    }
    snprintf(s->ruta, sizeof s->ruta, "%s", ruta);
    if (!kpuente_pueden(c, cambiar ? "shares.write" : "shares.read", ruta, cambiar ? "to change that" : "to see that", err, err_size))
        return false;
    if (!kaccesos_carpeta(ruta, &s->compartida)) {
        ERR("that folder is not shared (kintsugictl access share FOLDER)");
        return false;
    }
    if (!cambiar || s->compartida.escribir) return true;
    ERR("that folder is shared only to look");
    return false;
}

static int64_t entero(KValue encargo, const char* campo, int64_t si_no) {
    int64_t n = 0;
    return json_get_int(encargo, campo, &n) ? n : si_no;
}

static const char* texto(KValue encargo, const char* campo) {
    const char* s = json_get_string(encargo, campo);
    return s ? s : "";
}

// Las carpetas a las que llega quien llama: las compartidas enteras y, si solo puede con una de
// dentro, esa.
static bool carpetas(const Copia* c, JsonBuf* b) {
    KCompartida* lista = malloc(KACCESO_CARPETAS_MAX * sizeof *lista);
    if (!lista) return false;
    size_t n = kaccesos_carpetas(lista), dichas = 0;
    const KQuien* primero = kquien_primero(c->quien);
    const KPermiso* p = primero ? primero->permisos : c->permisos;
    size_t np = primero ? primero->n : c->n;
    json_buf_puts(b, "[");
    for (size_t i = 0; i < n; i++) {
        bool entera = false;
        for (size_t j = 0; j <= np && !entera; j++) {   // la compartida (j == 0) y luego los alcances
            const char* carpeta = j ? p[j - 1].alcance : lista[i].carpeta;
            if (j && (strcmp(p[j - 1].permiso, "shares.read") != 0 || !kcarpeta_valida(carpeta) ||
                      !kcarpeta_dentro(lista[i].carpeta, carpeta))) continue;
            KCompartida suya;
            if (!kpermiso_cubre(c->permisos, c->n, "shares.read", carpeta) || kquien_sin_permiso(c->quien, "shares.read", carpeta) ||
                !kaccesos_carpeta(carpeta, &suya) || strcmp(suya.carpeta, lista[i].carpeta) != 0) continue;
            bool escribir = lista[i].escribir && kpermiso_cubre(c->permisos, c->n, "shares.write", carpeta) &&
                            !kquien_sin_permiso(c->quien, "shares.write", carpeta);
            json_buf_puts(b, dichas++ ? ",{\"path\":" : "{\"path\":");
            json_put_string(b, carpeta);
            json_buf_printf(b, ",\"write\":%s,\"hidden\":%s}", escribir ? "true" : "false", lista[i].ocultos ? "true" : "false");
            entera = j == 0;
        }
    }
    json_buf_puts(b, "]");
    free(lista);
    return true;
}

static bool la_parte(KValue encargo, char parte[KARCHIVOS_PARTE + 1], char* err, size_t err_size) {
    const char* p = texto(encargo, "part");
    size_t n = strlen(p);
    if (n > KARCHIVOS_PARTE) {
        ERR("not a write in progress");
        return false;
    }
    memcpy(parte, p, n + 1);
    return true;
}

static bool escribir(const Sitio* s, KValue encargo, JsonBuf* b, char* err, size_t err_size) {
    char parte[KARCHIVOS_PARTE + 1];
    if (!la_parte(encargo, parte, err, err_size)) return false;
    const char* datos = texto(encargo, "data");
    size_t n = 0;
    char* bytes = strlen(datos) <= KARCHIVOS_TROZO * 4 / 3 + 8 ? base64_decode(datos, &n) : NULL;
    if (!bytes) {
        ERR("data has to be base64, at most %u bytes at a time", KARCHIVOS_TROZO);
        return false;
    }
    bool ok = karchivos_escribir(en(s), parte, entero(encargo, "from", 0), bytes, n, err, err_size);
    free(bytes);
    if (ok) json_buf_printf(b, "\"%s\"", parte);
    return ok;
}

// Lo que cambia algo se apunta; un trozo de un archivo que aún no tiene su nombre, no.
static bool hacer(const Copia* c, KValue e, JsonBuf* b, char* err, size_t err_size) {
    static const struct { const char* op; bool cambia, se_apunta; } OPS[] = {
        { "info", false, false }, { "list", false, false }, { "read", false, false }, { "write", true, false },
        { "finish", true, true }, { "discard", true, false }, { "make_dir", true, true }, { "move", true, true },
        { "copy", false, false },
        { "remove", true, true },
    };
    const char* op = texto(e, "op");
    if (!strcmp(op, "folders")) return carpetas(c, b);
    size_t i = 0;
    while (i < sizeof OPS / sizeof *OPS && strcmp(OPS[i].op, op)) i++;
    if (i == sizeof OPS / sizeof *OPS) {
        ERR("unknown operation: %.40s", op);
        return false;
    }
    Sitio* s = malloc(2 * sizeof *s);   // grandes para la pila de un módulo
    if (!s) {
        ERR("out of memory");
        return false;
    }
    bool ok = sitio(c, e, "path", OPS[i].cambia, &s[0], err, err_size);
    bool intentado = ok;
    size_t antes = b->len;
    if (!ok) {}
    else if (!strcmp(op, "info")) ok = karchivos_info(en(s), b, err, err_size);
    else if (!strcmp(op, "list")) ok = karchivos_listar(en(s), texto(e, "after"), b, err, err_size);
    else if (!strcmp(op, "read")) {
        int64_t cuanto = entero(e, "length", KARCHIVOS_TROZO);
        ok = karchivos_leer(en(s), entero(e, "from", 0), cuanto > 0 && cuanto <= KARCHIVOS_TROZO ? (size_t)cuanto : 0, b, err, err_size);
    } else if (!strcmp(op, "write")) ok = escribir(s, e, b, err, err_size);
    else if (!strcmp(op, "finish")) ok = karchivos_acabar(en(s), texto(e, "part"), kv_is_true(dc_dict_get(e, "replace")), err, err_size);
    else if (!strcmp(op, "discard")) ok = karchivos_descartar(en(s), texto(e, "part"), err, err_size);
    else if (!strcmp(op, "make_dir")) ok = karchivos_carpeta(en(s), err, err_size);
    else if (!strcmp(op, "move")) {
        ok = sitio(c, e, "to", true, &s[1], err, err_size);
        intentado = ok;
        ok = ok && karchivos_mover(en(s), en(s + 1), err, err_size);
    } else if (!strcmp(op, "copy")) {
        // Deja una parte en el destino, como write: lo que se apunta es finish.
        char parte[KARCHIVOS_PARTE + 1];
        ok = sitio(c, e, "to", true, &s[1], err, err_size) && la_parte(e, parte, err, err_size) &&
             karchivos_copiar(en(s), en(s + 1), parte, entero(e, "from", 0), b, err, err_size);
    } else {
        bool queda = false;
        ok = karchivos_quitar(en(s), &queda, err, err_size);
        if (ok) json_buf_puts(b, queda ? "{\"more\":true}" : "{\"more\":false}");
    }
    if (ok && b->len == antes) json_buf_puts(b, "true");
    if (intentado && OPS[i].se_apunta) {
        char quien[KNOMBRE_MAX + 16], accion[32];
        kpuente_persona(c, quien, sizeof quien);
        snprintf(accion, sizeof accion, "files.%s", op);
        kauditar(quien, c->nombre, accion, s[0].ruta, ok, ok ? "" : err);
    }
    free(s);
    return ok;
}

char* kpuente_archivos(struct VM* vm, const char* encargo, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) {
        ERR("this VM is not a daemon script");
        return NULL;
    }
    KValue e = KV_NULL;
    char motivo[512] = "it could not be done";
    JsonBuf valor, b;
    json_buf_init(&valor);
    json_buf_init(&b);
    bool ok = json_parse(encargo, strlen(encargo), &e, NULL, 0) && dc_is_dict(e);
    if (!ok) snprintf(motivo, sizeof motivo, "not an order");
    ok = ok && hacer(&c, e, &valor, motivo, sizeof motivo);
    dc_release(e);
    if (ok) {
        json_buf_puts(&b, "{\"ok\":true,\"value\":");
        json_buf_put(&b, valor.data, valor.len);
    } else {
        json_buf_puts(&b, "{\"ok\":false,\"error\":");
        json_put_string(&b, motivo);
    }
    json_buf_puts(&b, "}");
    json_buf_free(&valor);
    char* salida = json_buf_take(&b);
    if (!salida) ERR("out of memory");
    return salida;
}
