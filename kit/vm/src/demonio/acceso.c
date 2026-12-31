// access.json: qué puede cada equipo (demonio/acceso.h). Lo usan el demonio, el
// instalador y el plugin `admin`; aquí no se decide nada sobre una conexión.
#define _GNU_SOURCE
#include "demonio/acceso.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

const KPersona* kacceso_persona(const KAcceso* a, const char* nombre) {
    for (size_t i = 0; i < a->n_personas; i++)
        if (strcmp(a->personas[i].nombre, nombre) == 0) return &a->personas[i];
    return NULL;
}

const KGrupo* kacceso_grupo(const KAcceso* a, const char* nombre) {
    for (size_t i = 0; i < a->n_grupos; i++)
        if (strcmp(a->grupos[i].nombre, nombre) == 0) return &a->grupos[i];
    return NULL;
}

static bool sumar(const KPermisos* p, KPermiso out[KPERMISOS_MAX], size_t* n) {
    for (size_t i = 0; i < p->n; i++) {
        bool esta = false;
        for (size_t j = 0; j < *n && !esta; j++)
            esta = !strcmp(out[j].permiso, p->lista[i].permiso) && !strcmp(out[j].alcance, p->lista[i].alcance);
        if (esta) continue;
        if (*n == KPERMISOS_MAX) return false;
        out[(*n)++] = p->lista[i];
    }
    return true;
}

bool kacceso_permisos(const KAcceso* a, const KPersona* p, KPermiso out[KPERMISOS_MAX], size_t* n) {
    *n = 0;
    if (!sumar(&p->permisos, out, n)) return false;
    for (size_t i = 0; i < p->n_grupos; i++) {
        const KGrupo* g = kacceso_grupo(a, p->grupos[i]);
        if (!g || !sumar(&g->permisos, out, n)) return false;
    }
    return true;
}

// ============================================================================
// Cambios
// ============================================================================

static bool nombre_bien(const char* nombre, char* err, size_t err_size) {
    if (knombre_valido(nombre)) return true;
    ERR("invalid name: \"%.80s\" (lowercase letters, digits, '_' and '-', up to %d)", nombre, KNOMBRE_MAX);
    return false;
}

// Lo que se da entre todos los grupos y la lista de cada uno tiene que caber en una conexión.
static bool caben(const KAcceso* a, char* err, size_t err_size) {
    KPermiso todos[KPERMISOS_MAX];
    size_t n;
    for (size_t i = 0; i < a->n_personas; i++) {
        if (kacceso_permisos(a, &a->personas[i], todos, &n)) continue;
        ERR("too many permissions for \"%s\", with its groups (at most %d)", a->personas[i].nombre, KPERMISOS_MAX);
        return false;
    }
    return true;
}

static bool cambiar_lista(KPermisos* d, const KPermiso* p, size_t n, char* err, size_t err_size) {
    if (n > KPERMISOS_MAX) {
        ERR("too many permissions (at most %d)", KPERMISOS_MAX);
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!kpermiso_valido_remoto(p[i].permiso, p[i].alcance, err, err_size)) return false;
    }
    KPermiso* lista = malloc((n ? n : 1) * sizeof *lista);
    if (!lista) {
        ERR("out of memory");
        return false;
    }
    if (n) memcpy(lista, p, n * sizeof *lista);
    free(d->lista);
    *d = (KPermisos){ lista, n };
    return true;
}

// Un sitio más, a cero, en una lista que crece; NULL si no hay (ya dijo por qué).
static void* uno_mas(void** lista, size_t* n, size_t max, size_t size, const char* que, char* err, size_t err_size) {
    if (*n >= max) {
        ERR("too many %s (at most %zu)", que, max);
        return NULL;
    }
    char* mas = realloc(*lista, (*n + 1) * size);
    if (!mas) {
        ERR("out of memory");
        return NULL;
    }
    *lista = mas;
    return memset(mas + (*n)++ * size, 0, size);
}

bool kacceso_poner(KAcceso* a, const char* nombre, const KPermiso* p, size_t n, char* err, size_t err_size) {
    if (!nombre_bien(nombre, err, err_size)) return false;
    KPersona* persona = (KPersona*)kacceso_persona(a, nombre);
    if (!persona) {
        persona = uno_mas((void**)&a->personas, &a->n_personas, KACCESO_PERSONAS_MAX, sizeof *persona, "computers",
                          err, err_size);
        if (!persona) return false;
        snprintf(persona->nombre, sizeof persona->nombre, "%s", nombre);
        persona->activa = true;
    }
    return cambiar_lista(&persona->permisos, p, n, err, err_size) && caben(a, err, err_size);
}

static KPersona* la_persona(KAcceso* a, const char* nombre, char* err, size_t err_size) {
    KPersona* p = (KPersona*)kacceso_persona(a, nombre);
    if (!p) ERR("there is no computer called \"%.80s\" (kintsugictl access list)", nombre);
    return p;
}

bool kacceso_encender(KAcceso* a, const char* nombre, bool activa, char* err, size_t err_size) {
    KPersona* p = la_persona(a, nombre, err, err_size);
    if (p) p->activa = activa;
    return p != NULL;
}

bool kacceso_poner_grupos(KAcceso* a, const char* nombre, const char* const* grupos, size_t n,
                          char* err, size_t err_size) {
    KPersona* p = la_persona(a, nombre, err, err_size);
    if (!p) return false;
    p->n_grupos = 0;
    for (size_t i = 0; i < n; i++) {
        if (!kacceso_grupo(a, grupos[i])) {
            ERR("there is no group called \"%.80s\"", grupos[i]);
            return false;
        }
        bool esta = false;
        for (size_t j = 0; j < p->n_grupos; j++) esta |= strcmp(p->grupos[j], grupos[i]) == 0;
        if (esta) continue;
        if (p->n_grupos == KACCESO_GRUPOS_DE_UNO) {
            ERR("too many groups for \"%s\" (at most %d)", nombre, KACCESO_GRUPOS_DE_UNO);
            return false;
        }
        snprintf(p->grupos[p->n_grupos++], sizeof *p->grupos, "%s", grupos[i]);
    }
    return caben(a, err, err_size);
}

bool kacceso_quitar(KAcceso* a, const char* nombre) {
    KPersona* p = (KPersona*)kacceso_persona(a, nombre);
    if (!p) return false;
    free(p->permisos.lista);
    *p = a->personas[--a->n_personas];
    return true;
}

bool kacceso_poner_grupo(KAcceso* a, const char* nombre, const KPermiso* p, size_t n, char* err, size_t err_size) {
    if (!nombre_bien(nombre, err, err_size)) return false;
    KGrupo* g = (KGrupo*)kacceso_grupo(a, nombre);
    if (!g) {
        g = uno_mas((void**)&a->grupos, &a->n_grupos, KACCESO_GRUPOS_MAX, sizeof *g, "groups", err, err_size);
        if (!g) return false;
        snprintf(g->nombre, sizeof g->nombre, "%s", nombre);
    }
    return cambiar_lista(&g->permisos, p, n, err, err_size) && caben(a, err, err_size);
}

bool kacceso_quitar_grupo(KAcceso* a, const char* nombre, char* err, size_t err_size) {
    KGrupo* g = (KGrupo*)kacceso_grupo(a, nombre);
    if (!g) {
        ERR("there is no group called \"%.80s\"", nombre);
        return false;
    }
    for (size_t i = 0; i < a->n_personas; i++) {
        KPersona* p = &a->personas[i];
        size_t quedan = 0;
        for (size_t j = 0; j < p->n_grupos; j++) {
            if (strcmp(p->grupos[j], nombre) == 0) continue;
            if (quedan != j) memcpy(p->grupos[quedan], p->grupos[j], sizeof *p->grupos);
            quedan++;
        }
        p->n_grupos = quedan;
    }
    free(g->permisos.lista);
    *g = a->grupos[--a->n_grupos];
    return true;
}

const KCompartida* kacceso_carpeta(const KAcceso* a, const char* ruta) {
    const KCompartida* mejor = NULL;
    for (size_t i = 0; i < a->n_carpetas; i++) {
        const KCompartida* c = &a->carpetas[i];
        if (kcarpeta_dentro(c->carpeta, ruta) && (!mejor || strlen(c->carpeta) > strlen(mejor->carpeta))) mejor = c;
    }
    return mejor;
}

static KCompartida* la_carpeta(KAcceso* a, const char* carpeta) {
    for (size_t i = 0; i < a->n_carpetas; i++)
        if (strcmp(a->carpetas[i].carpeta, carpeta) == 0) return &a->carpetas[i];
    return NULL;
}

bool kacceso_compartir(KAcceso* a, const char* carpeta, bool escribir, bool ocultos, char* err, size_t err_size) {
    if (!kcarpeta_valida(carpeta)) {
        ERR("not a folder that can be shared: \"%.200s\"", carpeta ? carpeta : "");
        return false;
    }
    KCompartida* c = la_carpeta(a, carpeta);
    if (!c) c = uno_mas((void**)&a->carpetas, &a->n_carpetas, KACCESO_CARPETAS_MAX, sizeof *c, "shared folders", err, err_size);
    if (!c) return false;
    snprintf(c->carpeta, sizeof c->carpeta, "%s", carpeta);
    c->escribir = escribir;
    c->ocultos = ocultos;
    return true;
}

bool kacceso_no_compartir(KAcceso* a, const char* carpeta) {
    KCompartida* c = la_carpeta(a, carpeta);
    if (!c) return false;
    *c = a->carpetas[--a->n_carpetas];
    return true;
}

bool kacceso_cuenta_apagada(const KAcceso* a, const char* cuenta) {
    for (size_t i = 0; i < a->n_apagadas; i++)
        if (strcmp(a->apagadas[i], cuenta) == 0) return true;
    return false;
}

bool kacceso_apagar_cuenta(KAcceso* a, const char* cuenta, bool apagada, char* err, size_t err_size) {
    size_t i = 0;
    while (i < a->n_apagadas && strcmp(a->apagadas[i], cuenta) != 0) i++;
    bool esta = i < a->n_apagadas;
    if (esta == apagada) return true;
    if (esta) {
        if (i != --a->n_apagadas) memcpy(a->apagadas[i], a->apagadas[a->n_apagadas], sizeof *a->apagadas);
        return true;
    }
    char* sitio = uno_mas((void**)&a->apagadas, &a->n_apagadas, KACCESO_APAGADAS_MAX, sizeof *a->apagadas, "locked users", err, err_size);
    if (sitio) snprintf(sitio, KACCESO_CUENTA_MAX, "%s", cuenta);
    return sitio != NULL;
}

void kacceso_anotar(KAcceso* a, const char* hora, const char* por, const char* accion, const char* objetivo) {
    if (a->n_cambios == KACCESO_CAMBIOS_MAX)
        memmove(a->cambios, a->cambios + 1, --a->n_cambios * sizeof *a->cambios);
    KCambio* c = &a->cambios[a->n_cambios++];
    c->serie = ++a->serie;
    snprintf(c->hora, sizeof c->hora, "%s", hora);
    snprintf(c->por, sizeof c->por, "%s", por);
    snprintf(c->accion, sizeof c->accion, "%s", accion);
    snprintf(c->objetivo, sizeof c->objetivo, "%s", objetivo);
}

void kacceso_liberar(KAcceso* a) {
    for (size_t i = 0; i < a->n_grupos; i++) free(a->grupos[i].permisos.lista);
    for (size_t i = 0; i < a->n_personas; i++) free(a->personas[i].permisos.lista);
    free(a->grupos);
    free(a->personas);
    free(a->carpetas);
    free(a->apagadas);
    memset(a, 0, sizeof *a);
}

// ============================================================================
// El archivo
// ============================================================================

typedef struct {
    KAcceso* a;
    char*    err;
    size_t   err_size;
    bool     ok;
} Vuelta;

static bool leer_grupo(const char* nombre, KValue v, void* ud) {
    Vuelta* u = ud;
    KPermiso p[KPERMISOS_MAX];
    size_t n = 0;
    u->ok = kpermisos_leer(v, true, p, &n) && kacceso_poner_grupo(u->a, nombre, p, n, u->err, u->err_size);
    return u->ok;   // false: no sigue
}

static bool leer_persona(const char* nombre, KValue v, void* ud) {
    Vuelta* u = ud;
    KPermiso p[KPERMISOS_MAX];
    size_t n = 0;
    KValue activa = dc_is_dict(v) ? dc_dict_get(v, "enabled") : KV_NULL;
    KValue grupos = dc_is_dict(v) ? dc_dict_get(v, "groups") : KV_NULL;
    const char* de[KACCESO_GRUPOS_DE_UNO];
    u->ok = kv_is_bool(activa) && dc_is_array(grupos) && dc_array_len(grupos) <= KACCESO_GRUPOS_DE_UNO &&
            kpermisos_leer(dc_dict_get(v, "permissions"), true, p, &n);
    uint32_t n_grupos = u->ok ? dc_array_len(grupos) : 0;
    for (uint32_t i = 0; i < n_grupos; i++) {
        KValue g = dc_array_get(grupos, i);
        de[i] = dc_is_string(g) ? dc_string_chars(g) : "";
    }
    u->ok = u->ok && kacceso_poner(u->a, nombre, p, n, u->err, u->err_size) &&
            kacceso_poner_grupos(u->a, nombre, de, n_grupos, u->err, u->err_size) &&
            kacceso_encender(u->a, nombre, kv_is_true(activa), u->err, u->err_size);
    return u->ok;
}

static void texto(KValue obj, const char* campo, char* dst, size_t size) {
    const char* s = json_get_string(obj, campo);
    snprintf(dst, size, "%s", s ? s : "");
}

static bool leer_carpetas(KAcceso* a, KValue lista, char* err, size_t err_size) {
    if (kv_is_null(lista)) return true;
    if (!dc_is_array(lista)) return false;
    for (uint32_t i = 0; i < dc_array_len(lista); i++) {
        KValue v = dc_array_get(lista, i);
        KValue escribir = dc_is_dict(v) ? dc_dict_get(v, "write") : KV_NULL;
        KValue ocultos = dc_is_dict(v) ? dc_dict_get(v, "hidden") : KV_NULL;
        if (!kv_is_bool(escribir) || !kv_is_bool(ocultos) ||
            !kacceso_compartir(a, json_get_string(v, "folder"), kv_is_true(escribir), kv_is_true(ocultos), err, err_size)) return false;
    }
    return true;
}

static bool leer_apagadas(KAcceso* a, KValue lista, char* err, size_t err_size) {
    if (kv_is_null(lista)) return true;
    if (!dc_is_array(lista)) return false;
    for (uint32_t i = 0; i < dc_array_len(lista); i++) {
        KValue v = dc_array_get(lista, i);
        if (!dc_is_string(v) || !*dc_string_chars(v) || strlen(dc_string_chars(v)) >= KACCESO_CUENTA_MAX ||
            !kacceso_apagar_cuenta(a, dc_string_chars(v), true, err, err_size)) return false;
    }
    return true;
}

static bool leer_cambios(KAcceso* a, KValue lista) {
    if (!dc_is_array(lista) || dc_array_len(lista) > KACCESO_CAMBIOS_MAX) return false;
    for (uint32_t i = 0; i < dc_array_len(lista); i++) {
        KValue v = dc_array_get(lista, i);
        KCambio* c = &a->cambios[i];
        if (!dc_is_dict(v) || !json_get_int(v, "serial", &c->serie)) return false;
        texto(v, "time", c->hora, sizeof c->hora);
        texto(v, "by", c->por, sizeof c->por);
        texto(v, "action", c->accion, sizeof c->accion);
        texto(v, "target", c->objetivo, sizeof c->objetivo);
        a->n_cambios++;
    }
    return true;
}

bool kacceso_leer(const char* json, size_t len, KAcceso* out, char* err, size_t err_size) {
    memset(out, 0, sizeof *out);
    KValue obj = KV_NULL;
    char perr[96] = "";
    if (!json_parse(json, len, &obj, perr, sizeof perr)) {
        ERR("access.json is not valid JSON: %s", perr);
        return false;
    }
    ERR("access.json has missing or invalid fields");
    int64_t version = 0;
    KValue personas = dc_is_dict(obj) ? dc_dict_get(obj, "people") : KV_NULL;
    KValue grupos = dc_is_dict(obj) ? dc_dict_get(obj, "groups") : KV_NULL;
    Vuelta u = { out, err, err_size, true };
    bool ok = dc_is_dict(personas) && dc_is_dict(grupos) && json_get_int(obj, "version", &version) && version == KACCESO_VERSION &&
              json_get_int(obj, "serial", &out->serie) && out->serie >= 0 && out->serie < INT64_MAX &&
              leer_cambios(out, dc_dict_get(obj, "changes")) &&
              leer_carpetas(out, dc_dict_get(obj, "shares"), err, err_size) &&
              leer_apagadas(out, dc_dict_get(obj, "users_off"), err, err_size);
    if (ok) dc_dict_foreach(grupos, leer_grupo, &u);   // antes: las personas los nombran
    if (ok && u.ok) dc_dict_foreach(personas, leer_persona, &u);
    if (ok) {
        KValue remoto = dc_dict_get(obj, "remote_admin");
        ok = kv_is_null(remoto) || kv_is_bool(remoto);
        out->admin_remoto = kv_is_true(remoto);
        KValue usuarios = dc_dict_get(obj, "remote_users");
        ok = ok && (kv_is_null(usuarios) || kv_is_bool(usuarios));
        out->usuarios_remotos = kv_is_true(usuarios);
        KValue pantalla = dc_dict_get(obj, "screen");
        ok = ok && (kv_is_null(pantalla) || kv_is_bool(pantalla));
        out->pantalla = kv_is_true(pantalla);
        KValue terminal = dc_dict_get(obj, "terminal");
        ok = ok && (kv_is_null(terminal) || (dc_is_string(terminal) && strlen(dc_string_chars(terminal)) < sizeof out->terminal));
        if (ok) texto(obj, "terminal", out->terminal, sizeof out->terminal);
        KValue equipo = dc_dict_get(obj, "name");
        ok = ok && (kv_is_null(equipo) || (dc_is_string(equipo) && kacceso_equipo_vale(dc_string_chars(equipo))));
        if (ok) texto(obj, "name", out->equipo, sizeof out->equipo);
    }
    ok = ok && u.ok;
    dc_release(obj);
    if (!ok) kacceso_liberar(out);
    return ok;
}

bool kacceso_abrir(const char* ruta, KAcceso* out, char* err, size_t err_size) {
    memset(out, 0, sizeof *out);
    struct stat st;
    if (lstat(ruta, &st) != 0 && errno == ENOENT) return true;
    size_t len = 0;
    char* json = kleer_archivo(ruta, KACCESO_TEXTO_MAX, &len, err, err_size);
    bool ok = json && kacceso_leer(json, len, out, err, err_size);
    free(json);
    return ok;
}

bool kacceso_equipo_vale(const char* nombre) { return knombre_valido(nombre) && strlen(nombre) < KACCESO_EQUIPO_MAX; }

void kacceso_equipo(const KAcceso* a, char out[KACCESO_EQUIPO_MAX]) {
    if (a && a->equipo[0]) {
        snprintf(out, KACCESO_EQUIPO_MAX, "%s", a->equipo);
        return;
    }
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    size_t n = 0;
    for (const char* p = host; *p && *p != '.' && n < KACCESO_EQUIPO_MAX - 1; p++) {
        char c = *p >= 'A' && *p <= 'Z' ? (char)(*p - 'A' + 'a') : *p;
        bool vale = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || (c == '-' && n);
        if (vale || n) out[n++] = vale ? c : '-';
    }
    out[n] = '\0';
    if (!n) snprintf(out, KACCESO_EQUIPO_MAX, "computer");
}

char* kacceso_json(const KAcceso* a) {
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"version\":%d,\"serial\":%lld%s%s%s", KACCESO_VERSION, (long long)a->serie,
                    a->admin_remoto ? ",\"remote_admin\":true" : "", a->usuarios_remotos ? ",\"remote_users\":true" : "", a->pantalla ? ",\"screen\":true" : "");
    if (a->terminal[0]) {
        json_buf_puts(&b, ",\"terminal\":");
        json_put_string(&b, a->terminal);
    }
    if (a->equipo[0]) {
        json_buf_puts(&b, ",\"name\":");
        json_put_string(&b, a->equipo);
    }
    for (size_t i = 0; i < a->n_apagadas; i++) {
        json_buf_puts(&b, i ? "," : ",\"users_off\":[");
        json_put_string(&b, a->apagadas[i]);
    }
    if (a->n_apagadas) json_buf_puts(&b, "]");
    json_buf_puts(&b, ",\"groups\":{");
    for (size_t i = 0; i < a->n_grupos; i++) {
        if (i) json_buf_puts(&b, ",");
        json_put_string(&b, a->grupos[i].nombre);
        json_buf_puts(&b, ":");
        kpermisos_json(&b, a->grupos[i].permisos.lista, a->grupos[i].permisos.n);
    }
    json_buf_puts(&b, "},\"people\":{");
    for (size_t i = 0; i < a->n_personas; i++) {
        const KPersona* p = &a->personas[i];
        if (i) json_buf_puts(&b, ",");
        json_put_string(&b, p->nombre);
        json_buf_printf(&b, ":{\"enabled\":%s,\"groups\":[", p->activa ? "true" : "false");
        for (size_t j = 0; j < p->n_grupos; j++) {
            if (j) json_buf_puts(&b, ",");
            json_put_string(&b, p->grupos[j]);
        }
        json_buf_puts(&b, "],\"permissions\":");
        kpermisos_json(&b, p->permisos.lista, p->permisos.n);
        json_buf_puts(&b, "}");
    }
    json_buf_puts(&b, "},\"shares\":[");
    for (size_t i = 0; i < a->n_carpetas; i++) {
        json_buf_puts(&b, i ? ",{\"folder\":" : "{\"folder\":");
        json_put_string(&b, a->carpetas[i].carpeta);
        json_buf_printf(&b, ",\"write\":%s,\"hidden\":%s}", a->carpetas[i].escribir ? "true" : "false",
                        a->carpetas[i].ocultos ? "true" : "false");
    }
    json_buf_puts(&b, "],\"changes\":[");
    for (size_t i = 0; i < a->n_cambios; i++) {
        const KCambio* c = &a->cambios[i];
        json_buf_printf(&b, "%s{\"serial\":%lld,\"time\":", i ? "," : "", (long long)c->serie);
        json_put_string(&b, c->hora);
        json_buf_puts(&b, ",\"by\":");
        json_put_string(&b, c->por);
        json_buf_puts(&b, ",\"action\":");
        json_put_string(&b, c->accion);
        json_buf_puts(&b, ",\"target\":");
        json_put_string(&b, c->objetivo);
        json_buf_puts(&b, "}");
    }
    json_buf_puts(&b, "]}\n");
    return json_buf_take(&b);
}
