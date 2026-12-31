// Conexiones remotas: llegan por kintsugi-gateway con `remote TOKEN` y tienen
// los permisos que access.json da a ese equipo (accesos.c) y nada más.
#define _GNU_SOURCE
#include "protocolo.h"
#include "logging.h"
#include "utils/base64.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// Las de un equipo, con las que se están cerrando: también ocupan sitio.
#define CONEXIONES_POR_EQUIPO 16

bool kremota_mismo(const KConexionD* c, const char* nombre) {
    return c->remota && strcmp(c->remoto.nombre, nombre) == 0;
}

static void ruta_remota(const char* nombre, char* out, size_t size) {
    snprintf(out, size, "%s/%s.json", D.op.rutas.remoto, nombre);
}

// ¿Sigue guardado este cuerpo (remote/NOMBRE.json)? Deja su fecha en *mtime.
static bool remoto_guardado(const char* nombre, const char* cuerpo, struct timespec* mtime) {
    char ruta[PATH_MAX + 80];
    ruta_remota(nombre, ruta, sizeof ruta);
    struct stat st;
    if (stat(ruta, &st) != 0) return false;
    size_t len = 0;
    char* guardado = kleer_archivo(ruta, KTOKEN_REMOTO_TEXTO_MAX, &len, NULL, 0);
    if (!guardado) return false;
    while (len > 0 && (guardado[len - 1] == '\n' || guardado[len - 1] == '\r')) guardado[--len] = '\0';
    bool igual = strcmp(guardado, cuerpo) == 0;
    free(guardado);
    *mtime = st.st_mtim;
    return igual;
}

static void cerrar_con(KConexionD* c, const char* codigo, const char* err) {
    LOG_INFO("Remote connection \"%s\" closed: %s", c->remoto.nombre, err);
    kresponder_error(c, codigo, "%s", err);
    c->cerrar = true;
    c->espera_limite_ms = 0;
    kterminal_soltar(c);
    kremota_caducar(c);
}

void kremota_caducar(KConexionD* c) {
    if (!c->remoto_quien) return;
    atomic_store(&c->remoto_quien->caducado, true);
    kquien_soltar(c->remoto_quien);
    c->remoto_quien = NULL;
}

// Si access.json cambió, sus permisos son los de ahora.
static bool permisos_al_dia(KConexionD* c) {
    uint64_t version = kaccesos_version();
    if (version == c->remoto_acceso) return true;
    // Desde lo firmado: es lo que vale para quien no está en el archivo.
    KTokenRemoto t;
    char err[256] = "";
    const char* codigo = "invalid_token";
    if (ktoken_remoto_cuerpo_leer(c->remoto_cuerpo, strlen(c->remoto_cuerpo), &t, err, sizeof err))
        codigo = kaccesos_aplicar(&t, err, sizeof err);
    if (codigo) {
        cerrar_con(c, codigo, err);
        return false;
    }
    kremota_caducar(c);   // lo que tenga en cola se pidió con los permisos de antes
    c->remoto = t;
    c->remoto_acceso = version;
    if (!kterminal_permitida(c)) {
        cerrar_con(c, "no_permission", "the terminal was closed: that computer does not allow it any more");
        return false;
    }
    return true;
}

// ¿Sigue valiendo el token de la conexión? Si no, responde y la cierra. El
// archivo se vuelve a leer solo si cambió su fecha (un stat por orden).
bool kremota_vigente(KConexionD* c) {
    time_t ahora = time(NULL);
    c->remoto_visto = ahora;
    const char* motivo = NULL;
    if ((int64_t)ahora >= c->remoto.caduca) {
        motivo = "expired";
    } else {
        char ruta[PATH_MAX + 80];
        ruta_remota(c->remoto.nombre, ruta, sizeof ruta);
        struct stat st;
        if (stat(ruta, &st) != 0) motivo = "revoked";
        else if (st.st_mtim.tv_sec != c->remoto_mtime.tv_sec || st.st_mtim.tv_nsec != c->remoto_mtime.tv_nsec) {
            if (!remoto_guardado(c->remoto.nombre, c->remoto_cuerpo, &c->remoto_mtime)) motivo = "revoked";
        }
    }
    if (!motivo) return permisos_al_dia(c);
    cerrar_con(c, motivo, strcmp(motivo, "expired") == 0 ? "the remote token expired"
                                                         : "the remote token was removed or replaced");
    return false;
}

bool kremota_de_pasarela(KConexionD* c, const char* orden) {
    if (D.op.pasarela_uid < 0) {
        kresponder_error(c, "remote", "remote connections are not enabled: set up a gateway first");
        return false;
    }
    if ((long)c->uid != D.op.pasarela_uid) {
        LOG_WARN("PID %d (uid %d): %s refused, only the gateway can open remote connections",
                 (int)c->pid, (int)c->uid, orden);
        kresponder_error(c, "denied", "only kintsugi-gateway can open remote connections");
        return false;
    }
    if (c->ordenes > 1 || c->remota) {
        kresponder_error(c, "usage", "%s must be the first command of the connection", orden);
        c->cerrar = true;
        return false;
    }
    return true;
}

const char* kremota_token(const char* token_b64, KTokenRemoto* t, char** cuerpo, struct timespec* mtime,
                          char* err, size_t err_size) {
    size_t len = 0, cuerpo_len = 0;
    char* texto = token_b64 ? base64_decode(token_b64, &len) : NULL;
    if (!texto) {
        snprintf(err, err_size, "the remote token is not valid base64");
        return "invalid_token";
    }
    const char* codigo = NULL;
    char* suyo = NULL;
    struct timespec fecha;
    if (!ktoken_remoto_leer(texto, len, D.op.rutas.clave_publica, t, &cuerpo_len, err, err_size)) {
        codigo = "invalid_token";
    } else if (t->caduca <= (int64_t)time(NULL)) {
        codigo = "expired";
        snprintf(err, err_size, "the remote token \"%s\" expired", t->nombre);
    } else if (!(suyo = strndup(texto, cuerpo_len)) || !remoto_guardado(t->nombre, suyo, &fecha)) {
        codigo = "revoked";
        snprintf(err, err_size, "the remote token \"%s\" was removed or replaced", t->nombre);
    }
    explicit_bzero(texto, len);
    free(texto);
    if (!codigo && cuerpo) {
        *cuerpo = suyo;
        *mtime = fecha;
    } else {
        free(suyo);
    }
    return codigo;
}

// remote TOKEN: la primera orden de una conexión de la pasarela.
void korden_remote(KConexionD* c, const KPeticion* p) {
    if (!kremota_de_pasarela(c, "remote")) return;
    KTokenRemoto t;
    char err[256] = "";
    char* cuerpo = NULL;
    const char* codigo = kremota_token(kpeticion_resto(p, 1), &t, &cuerpo, &c->remoto_mtime, err, sizeof err);
    // La versión, antes: si el archivo cambia entre medias, la orden siguiente lo vuelve a mirar.
    uint64_t version = kaccesos_version();
    if (!codigo) codigo = kaccesos_aplicar(&t, err, sizeof err);
    size_t suyas = 0;
    for (size_t i = 0; !codigo && i < D.n_conexiones; i++) suyas += kremota_mismo(D.conexiones[i], t.nombre);
    if (suyas >= CONEXIONES_POR_EQUIPO) {
        codigo = "limit";
        snprintf(err, sizeof err, "too many connections from \"%s\" (at most %d)", t.nombre, CONEXIONES_POR_EQUIPO);
    }
    if (codigo) {
        free(cuerpo);
        LOG_WARN("Remote token refused: %s", err);
        kresponder_error(c, codigo, "%s", err);
        return;
    }
    c->remota = true;
    c->remoto = t;
    c->remoto_cuerpo = cuerpo;
    c->remoto_token = strdup(kpeticion_resto(p, 1));
    c->remoto_acceso = version;
    c->remoto_desde = c->remoto_visto = time(NULL);
    LOG_INFO("Remote connection \"%s\" (serial %lld) through the gateway", t.nombre, (long long)t.serie);
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"remote\":");
    json_put_string(&b, t.nombre);
    json_buf_printf(&b, ",\"expires\":%lld,\"permissions\":", (long long)t.caduca);
    kpermisos_json(&b, t.permisos, t.n_permisos);
    krespuesta_enviar(c, &b);
}

// ============================================================================
// Quién está y qué se hizo
// ============================================================================

void korden_people(KConexionD* c, const KPeticion* p) {
    (void)p;
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"people\":[");
    bool primera = true;
    for (size_t i = 0; i < D.n_conexiones; i++) {
        const KConexionD* r = D.conexiones[i];
        if (!r->remota || r->cerrar) continue;
        // Una vez cada uno, con sus conexiones.
        time_t desde = r->remoto_desde;
        size_t cuantas = 0;
        bool contada = false;
        for (size_t j = 0; j < D.n_conexiones; j++) {
            const KConexionD* o = D.conexiones[j];
            if (!o->remota || o->cerrar || strcmp(o->remoto.nombre, r->remoto.nombre) != 0) continue;
            contada |= j < i;
            cuantas++;
            if (o->remoto_desde < desde) desde = o->remoto_desde;
        }
        if (contada) continue;
        json_buf_puts(&b, primera ? "{\"name\":" : ",{\"name\":");
        primera = false;
        json_put_string(&b, r->remoto.nombre);
        json_buf_printf(&b, ",\"since\":%lld,\"connections\":%zu}", (long long)desde, cuantas);
    }
    json_buf_puts(&b, "]");
    krespuesta_enviar(c, &b);
}

void korden_audit(KConexionD* c, const KPeticion* p) {
    size_t n = p->argv[1] ? (size_t)strtoul(p->argv[1], NULL, 10) : 50;
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"entries\":");
    kauditoria_json(n == 0 || n > 1000 ? 1000 : n, &b);
    krespuesta_enviar(c, &b);
}
