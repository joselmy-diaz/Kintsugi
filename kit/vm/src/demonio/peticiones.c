// Emparejar porque lo pide otro equipo, sin nadie delante de este: quien administra
// deja de antemano unos cuantos tokens de un solo uso (`kintsugictl remote offer
// MODULE`) y un módulo que enseña el código en su pantalla.
//
// `pair-request` abre un código para el siguiente token y se lo da al módulo, llamando a
// su función exportada `pair_show({name, host, code, seconds, computer})`. Si devuelve true, el
// código queda abierto; si no, se anula. Al acabar, sea como sea, `pair_show(null)`.
// Quien pide no recibe el código: tiene que verlo.
//
// El demonio no puede hacer tokens (la clave es de root): solo da los que le dejaron, y
// un token quitado con `remote remove` deja de ofrecerse. Se guardan en
// state/pair_requests.json (0600), porque tienen que seguir al reiniciar.
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/codigo.h"
#include "logging.h"
#include <stdlib.h>
#include <string.h>

#define OFRECIDOS_MAX 16
#define SEGUNDOS 120          // lo que se enseña un código
#define FUNCION "pair_show"
#define QUIEN "daemon"        // nombre reservado: ningún script se llama así
#define ARCHIVO_MAX (256u * 1024)

static struct {
    bool   leido;
    char   modulo[KNOMBRE_MAX + 1];
    char*  tokens[OFRECIDOS_MAX];    // en base64
    size_t n;
} O;   // del hilo principal

static void ruta(char* out, size_t size) {
    snprintf(out, size, "%s/pair_requests.json", D.op.rutas.estado);
}

static void quitar(size_t i) {
    explicit_bzero(O.tokens[i], strlen(O.tokens[i]));
    free(O.tokens[i]);
    memmove(&O.tokens[i], &O.tokens[i + 1], (O.n - i - 1) * sizeof O.tokens[0]);
    O.n--;
}

static bool guardar(void) {
    char donde[PATH_MAX + 32], err[256] = "";
    ruta(donde, sizeof donde);
    JsonBuf b;
    json_buf_init(&b);
    json_buf_puts(&b, "{\"version\":1,\"module\":");
    json_put_string(&b, O.modulo);
    json_buf_puts(&b, ",\"tokens\":[");
    for (size_t i = 0; i < O.n; i++) {
        if (i) json_buf_puts(&b, ",");
        json_put_string(&b, O.tokens[i]);
    }
    json_buf_puts(&b, "]}");
    bool ok = b.data && kescribir_atomico(donde, b.data, b.len, 0600, err, sizeof err);
    if (b.data) explicit_bzero(b.data, b.len);
    json_buf_free(&b);
    if (!ok) LOG_ERROR("Could not save the pairing requests: %s", err[0] ? err : "out of memory");
    return ok;
}

static void leer(void) {
    if (O.leido) return;
    O.leido = true;
    char donde[PATH_MAX + 32], err[96];
    ruta(donde, sizeof donde);
    size_t len = 0;
    char* texto = kleer_archivo(donde, ARCHIVO_MAX, &len, NULL, 0);
    if (!texto) return;
    KValue v = KV_NULL;
    if (json_parse(texto, len, &v, err, sizeof err) && dc_is_dict(v)) {
        const char* modulo = json_get_string(v, "module");
        KValue lista = dc_dict_get(v, "tokens");
        if (modulo && knombre_valido(modulo) && dc_is_array(lista)) {
            snprintf(O.modulo, sizeof O.modulo, "%s", modulo);
            for (uint32_t i = 0; i < dc_array_len(lista) && O.n < OFRECIDOS_MAX; i++) {
                KValue t = dc_array_get(lista, i);
                if (dc_is_string(t) && (O.tokens[O.n] = strdup(dc_string_chars(t)))) O.n++;
            }
        }
    }
    dc_release(v);
    explicit_bzero(texto, len);
    free(texto);
}

// Fuera los que ya no valen: caducados, o quitados con `remote remove`.
static void repasar(void) {
    leer();
    size_t antes = O.n;
    for (size_t i = O.n; i-- > 0;) {
        KTokenRemoto t;
        char err[256];
        if (kremota_token(O.tokens[i], &t, NULL, NULL, err, sizeof err)) quitar(i);
    }
    if (O.n != antes) guardar();
}

void kpeticiones_soltar(void) {
    while (O.n) quitar(O.n - 1);
}

void kpeticiones_gastar(const char* token) {
    leer();
    for (size_t i = 0; i < O.n; i++)
        if (strcmp(O.tokens[i], token) == 0) {
            quitar(i);
            guardar();
            return;
        }
}

// Con D.lock para la cola del módulo. false: no se encoló, y `ll` lleva el motivo.
static bool encolar(KLlamada* ll) {
    pthread_mutex_lock(&D.lock);
    bool ok = kmodulo_encolar(ll);
    pthread_mutex_unlock(&D.lock);
    return ok;
}

void kpeticiones_acabada(void) {
    if (!O.modulo[0]) return;
    KLlamada* ll = kllamada_nueva(KLL_LLAMAR, O.modulo, FUNCION, "[null]");
    if (!ll) return;
    ll->quien = kquien_nuevo(KQUIEN_SCRIPT, QUIEN, true, NULL, 0, NULL);
    // Lo hace el propio demonio, y nadie espera la respuesta: al atenderla se suelta sola.
    if (!ll->quien || !encolar(ll)) kllamada_soltar(ll);
}

// ============================================================================
// pair-offer [MODULE TOKEN] (kintsugictl remote offer)
// ============================================================================

static void responder_ofrecidos(KConexionD* c) {
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"module\":");
    if (O.n) json_put_string(&b, O.modulo);
    else json_buf_puts(&b, "null");
    json_buf_puts(&b, ",\"names\":[");
    for (size_t i = 0; i < O.n; i++) {
        KTokenRemoto t;
        char err[256];
        bool vale = !kremota_token(O.tokens[i], &t, NULL, NULL, err, sizeof err);
        if (i) json_buf_puts(&b, ",");
        json_put_string(&b, vale ? t.nombre : "");
    }
    json_buf_puts(&b, "]");
    krespuesta_enviar(c, &b);
}

// ¿Está instalado ese módulo, y exporta la función que enseña los códigos?
static bool puede_mostrar(const char* modulo) {
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(modulo);
    bool ok = false;
    for (size_t i = 0; s && s->modulo.declara.module && i < s->modulo.declara.n_exports; i++)
        ok = ok || strcmp(s->modulo.declara.exports[i], FUNCION) == 0;
    pthread_mutex_unlock(&D.lock);
    return ok;
}

void korden_pair_offer(KConexionD* c, const KPeticion* p) {
    if (D.op.pasarela_uid < 0) {
        kresponder_error(c, "remote", "remote connections are not enabled: set up a gateway first");
        return;
    }
    repasar();
    if (p->argc == 1) {
        responder_ofrecidos(c);
        return;
    }
    if (p->argc > 3 || !knombre_valido(p->argv[1])) {
        kresponder_error(c, "usage", "usage: pair-offer [MODULE [TOKEN]]");
        return;
    }
    if (!puede_mostrar(p->argv[1])) {
        kresponder_error(c, "not_module", "\"%s\" is not an installed module that can show a code (it has to export %s)",
                         p->argv[1], FUNCION);
        return;
    }
    if (O.n && strcmp(O.modulo, p->argv[1]) != 0) {
        kresponder_error(c, "busy", "the requests are shown by \"%s\": turn them off first", O.modulo);
        return;
    }
    if (p->argc == 2) {   // solo saber si podría
        responder_ofrecidos(c);
        return;
    }
    // Como en pair-open: tener el token ya demuestra que se creó con la contraseña de administrador.
    KTokenRemoto t;
    char err[256] = "";
    const char* codigo = kremota_token(p->argv[2], &t, NULL, NULL, err, sizeof err);
    if (codigo) {
        kresponder_error(c, codigo, "%s", err);
        return;
    }
    if (O.n == OFRECIDOS_MAX) {
        kresponder_error(c, "limit", "at most %d", OFRECIDOS_MAX);
        return;
    }
    kpeticiones_gastar(p->argv[2]);   // si ya estaba, una sola vez
    char* copia = strdup(p->argv[2]);
    if (!copia) {
        kresponder_error(c, "error", "out of memory");
        return;
    }
    snprintf(O.modulo, sizeof O.modulo, "%s", p->argv[1]);
    O.tokens[O.n++] = copia;
    if (!guardar()) {
        quitar(O.n - 1);
        kresponder_error(c, "error", "it could not be saved");
        return;
    }
    LOG_INFO("Another computer can ask for \"%s\", with \"%s\"", t.nombre, O.modulo);
    responder_ofrecidos(c);
}

// ============================================================================
// pairing, pair-request NAME HOST (la pasarela)
// ============================================================================

void korden_pairing(KConexionD* c, const KPeticion* p) {
    (void)p;
    if (!kremota_de_pasarela(c, "pairing")) return;
    c->cerrar = true;
    kemparejar_revisar(false);
    repasar();
    char extra[64 + KACCESO_EQUIPO_MAX], equipo[KACCESO_EQUIPO_MAX];
    kaccesos_equipo(equipo);   // letras, cifras, '-' y '_': nada que escapar
    snprintf(extra, sizeof extra, ",\"open\":%s,\"requests\":%s,\"name\":\"%s\"", kemparejar_abierto(false) ? "true" : "false",
             O.n ? "true" : "false", equipo);
    kresponder_ok(c, extra);
}

// Lo que dice de sí mismo quien pide, y por dónde entró: se enseñan en una pantalla.
static bool texto_simple(const char* s, const char* mas, size_t max) {
    size_t n = strlen(s);
    if (n < 1 || n > max) return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || strchr(mas, *s))) return false;
    return true;
}

void korden_pair_request(KConexionD* c, const KPeticion* p) {
    if (!kremota_de_pasarela(c, "pair-request")) return;
    c->cerrar = true;
    if (p->argc != 3 || !texto_simple(p->argv[1], "._-", 64) || !texto_simple(p->argv[2], ".:[]", 64)) {
        kresponder_error(c, "usage", "usage: pair-request NAME");
        return;
    }
    kemparejar_revisar(false);
    repasar();
    if (!O.n) {
        kresponder_error(c, "requests", "that computer does not accept requests: ask for a code there (kintsugictl remote pair)");
        return;
    }
    if (kemparejar_abierto(true)) {
        kresponder_error(c, "busy", "that computer is already showing a code: try again in a moment");
        return;
    }
    KTokenRemoto t;
    char err[256] = "", codigo[KCODIGO_LARGO + 1];
    const char* mal = kremota_token(O.tokens[0], &t, NULL, NULL, err, sizeof err);
    // Al módulo lo llama quien tendrá ese token: no puede encender por él nada que no pudiera después.
    if (!mal) mal = kaccesos_aplicar(&t, err, sizeof err);
    if (mal) {
        kresponder_error(c, mal, "%s", err);
        return;
    }
    char args[400], equipo[KACCESO_EQUIPO_MAX];
    kaccesos_equipo(equipo);
    KLlamada* ll = NULL;
    if (kemparejar_codigo(codigo)) {
        // Todo comprobado arriba: nada que escapar.
        snprintf(args, sizeof args, "[{\"name\":\"%s\",\"host\":\"%s\",\"code\":\"%s\",\"seconds\":%d,\"computer\":\"%s\"}]", p->argv[1],
                 p->argv[2], codigo, SEGUNDOS, equipo);
        ll = kllamada_nueva(KLL_LLAMAR, O.modulo, FUNCION, args);
        explicit_bzero(args, sizeof args);
    }
    if (ll) ll->quien = kquien_nuevo(KQUIEN_SCRIPT, QUIEN, false, t.permisos, t.n_permisos, NULL);
    bool abierto = ll && ll->quien && kemparejar_abrir(codigo, O.tokens[0], t.nombre, SEGUNDOS, p->argv[1]);
    explicit_bzero(codigo, sizeof codigo);
    if (!abierto) {
        kllamada_soltar(ll);
        kresponder_error(c, "error", "that computer could not open a code");
        return;
    }
    ll->conexion = c->id;
    LOG_INFO("\"%s\" asks for access (\"%s\"): \"%s\" shows the code", p->argv[1], t.nombre, O.modulo);
    if (encolar(ll)) {
        c->cerrar = false;   // al contestar (kpeticion_contestar)
        c->esperando_modulo = c->pidiendo = true;
        return;
    }
    kpeticion_contestar(c, ll);
    kllamada_soltar(ll);
}

void kpeticion_contestar(KConexionD* c, const KLlamada* ll) {
    c->pidiendo = false;
    c->cerrar = true;
    if (ll->ok && ll->valor_json && strcmp(ll->valor_json, "true") == 0) {
        char extra[32];
        snprintf(extra, sizeof extra, ",\"seconds\":%d", SEGUNDOS);
        kresponder_ok(c, extra);
        return;
    }
    kemparejar_cancelar_peticion();
    // {error}: lo que dice el módulo es para quien pide. Lo demás, para el registro de aquí.
    KValue v = KV_NULL;
    char perr[96];
    const char* motivo = NULL;
    if (ll->ok && ll->valor_json && json_parse(ll->valor_json, strlen(ll->valor_json), &v, perr, sizeof perr) && dc_is_dict(v))
        motivo = json_get_string(v, "error");
    if (!ll->ok) LOG_WARN("The code could not be shown: %s", ll->error);
    kresponder_error(c, "requests", "%s", motivo ? motivo : "that computer could not show the code");
    dc_release(v);
}
