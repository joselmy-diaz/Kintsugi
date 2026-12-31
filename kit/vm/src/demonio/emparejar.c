// Emparejar con un código: dar un token remoto a otro equipo sin copiarlo.
//
// `kintsugictl remote pair` crea el token y abre un código con `pair-open`. El
// otro equipo no manda el código: demuestra que lo sabe con un HMAC-SHA256 atado
// a la huella del certificado que vio (FP) y a un número suyo (NONCE), y el
// demonio contesta con otro, que además cubre el token. La pasarela pone la FP
// de su certificado: con alguien en medio no son la misma y no sale el token.
//
//   PROOF_C = HMAC(código, "kintsugi-pair-1 client\n" FP "\n" NONCE)
//   PROOF_S = HMAC(código, "kintsugi-pair-1 server\n" FP "\n" NONCE "\n" TOKEN)
//
// Un código vale una vez, caduca y se anula tras FALLOS_MAX intentos malos. Solo
// está en esta memoria; el registro nunca dice códigos, pruebas ni tokens.
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/codigo.h"
#include "logging.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#define ABIERTOS_MAX 8
#define FALLOS_MAX 5
#define SEGUNDOS_MAX 600

typedef struct {
    char      codigo[KCODIGO_LARGO];     // normalizado, sin '\0'
    char      nombre[KNOMBRE_MAX + 1];  // el del token
    char*     token;                    // en base64; NULL: el sitio está libre
    long long limite_ms;
    int       fallos;
    char      pide[65];                 // el equipo que lo pidió (peticiones.c), o ""
} Codigo;

static Codigo abiertos[ABIERTOS_MAX];   // del hilo principal, como las conexiones

// Cuenta también el tiempo suspendido: un portátil dormido no alarga el plazo.
static long long reloj_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void soltar(Codigo* k) {
    bool peticion = k->pide[0];
    if (k->token) {
        explicit_bzero(k->token, strlen(k->token));
        free(k->token);
    }
    explicit_bzero(k, sizeof *k);
    if (peticion) kpeticiones_acabada();   // que deje de enseñarse
}

void kemparejar_revisar(bool todos) {
    long long ahora = 0;
    for (size_t i = 0; i < ABIERTOS_MAX; i++) {
        Codigo* k = &abiertos[i];
        if (!k->token) continue;
        if (!ahora) ahora = reloj_ms();
        if (!todos && k->limite_ms > ahora) continue;
        if (!todos) LOG_INFO("The pairing code of \"%s\" expired", k->nombre);
        else k->pide[0] = '\0';   // el demonio se para: los módulos también
        soltar(k);
    }
}

void kemparejar_revisar_tokens(void) {
    for (size_t i = 0; i < ABIERTOS_MAX; i++) {
        Codigo* k = &abiertos[i];
        KTokenRemoto t;
        char err[256];
        if (!k->token || !kremota_token(k->token, &t, NULL, NULL, err, sizeof err)) continue;
        LOG_INFO("The pairing code of \"%s\" is not valid any more: its access was removed", k->nombre);
        soltar(k);
    }
}

// Sin '-' y en mayúsculas; false si no son 16 de las 32 letras de los códigos.
static bool leer_codigo(const char* texto, char out[KCODIGO_LARGO]) {
    size_t n = 0;
    for (; *texto; texto++) {
        char ch = *texto >= 'a' && *texto <= 'z' ? (char)(*texto - 'a' + 'A') : *texto;
        if (ch == '-') continue;
        if (n == KCODIGO_LARGO || !strchr(KCODIGO_LETRAS, ch)) return false;
        out[n++] = ch;
    }
    return n == KCODIGO_LARGO;
}

// El del mismo nombre, que deja de valer, o el primer sitio libre; NULL si no hay.
static Codigo* sitio_para(const char* nombre) {
    Codigo* sitio = NULL;
    for (size_t i = 0; i < ABIERTOS_MAX; i++) {
        if (abiertos[i].token && strcmp(abiertos[i].nombre, nombre) == 0) return &abiertos[i];
        if (!abiertos[i].token && !sitio) sitio = &abiertos[i];
    }
    return sitio;
}

bool kemparejar_codigo(char out[KCODIGO_LARGO + 1]) {
    unsigned char azar[KCODIGO_LARGO];
    if (getrandom(azar, sizeof azar, 0) != sizeof azar) return false;
    for (size_t i = 0; i < sizeof azar; i++) out[i] = KCODIGO_LETRAS[azar[i] & 31];
    out[KCODIGO_LARGO] = '\0';
    explicit_bzero(azar, sizeof azar);
    return true;
}

bool kemparejar_abrir(const char* codigo, const char* token, const char* nombre, int segundos, const char* pide) {
    Codigo* sitio = sitio_para(nombre);
    Codigo nuevo = { .limite_ms = reloj_ms() + segundos * 1000LL };
    bool ok = sitio && leer_codigo(codigo, nuevo.codigo) && (nuevo.token = strdup(token));
    if (ok) {
        snprintf(nuevo.nombre, sizeof nuevo.nombre, "%s", nombre);
        snprintf(nuevo.pide, sizeof nuevo.pide, "%s", pide ? pide : "");
        soltar(sitio);
        *sitio = nuevo;
    }
    explicit_bzero(&nuevo, sizeof nuevo);
    return ok;
}

bool kemparejar_abierto(bool peticion) {
    for (size_t i = 0; i < ABIERTOS_MAX; i++)
        if (abiertos[i].token && (!peticion || abiertos[i].pide[0])) return true;
    return false;
}

void kemparejar_cancelar_peticion(void) {
    for (size_t i = 0; i < ABIERTOS_MAX; i++)
        if (abiertos[i].token && abiertos[i].pide[0]) soltar(&abiertos[i]);
}

static bool es_hex64(const char* s) {
    return s && strlen(s) == 64 && strspn(s, "0123456789abcdef") == 64;
}

// La prueba de un lado ("client" o "server"; esta con el token), en hexadecimal.
static bool prueba(const Codigo* k, const char* lado, const char* fp, const char* nonce, const char* token, char out[65]) {
    char* texto = NULL;
    int n = asprintf(&texto, "kintsugi-pair-1 %s\n%s\n%s%s%s", lado, fp, nonce, token ? "\n" : "", token ? token : "");
    if (n < 0) return false;
    unsigned char mac[EVP_MAX_MD_SIZE];
    unsigned int largo = 0;
    bool ok = HMAC(EVP_sha256(), k->codigo, KCODIGO_LARGO, (const unsigned char*)texto, (size_t)n, mac, &largo) &&
              largo == 32;
    explicit_bzero(texto, (size_t)n);
    free(texto);
    for (int i = 0; ok && i < 32; i++) snprintf(out + i * 2, 3, "%02x", mac[i]);
    return ok;
}

// ============================================================================
// pair-open CODE SECONDS TOKEN (kintsugictl remote pair)
// ============================================================================

void korden_pair_open(KConexionD* c, const KPeticion* p) {
    if (D.op.pasarela_uid < 0) {
        kresponder_error(c, "remote", "remote connections are not enabled: set up a gateway first");
        return;
    }
    char leido[KCODIGO_LARGO], *fin = NULL;
    long segundos = p->argc == 4 ? strtol(p->argv[2], &fin, 10) : 0;
    bool bien = p->argc == 4 && !*fin && segundos >= 1 && segundos <= SEGUNDOS_MAX && leer_codigo(p->argv[1], leido);
    explicit_bzero(leido, sizeof leido);
    if (!bien) {
        kresponder_error(c, "usage", "usage: pair-open CODE SECONDS TOKEN (a code of %d characters and at most %d seconds)",
                         KCODIGO_LARGO, SEGUNDOS_MAX);
        return;
    }
    KTokenRemoto t;
    char err[256] = "";
    const char* codigo = kremota_token(p->argv[3], &t, NULL, NULL, err, sizeof err);
    if (codigo) {
        kresponder_error(c, codigo, "%s", err);
        return;
    }
    kemparejar_revisar(false);
    if (!sitio_para(t.nombre)) {
        kresponder_error(c, "limit", "too many pairing codes are open (at most %d)", ABIERTOS_MAX);
        return;
    }
    if (!kemparejar_abrir(p->argv[1], p->argv[3], t.nombre, (int)segundos, NULL)) {
        kresponder_error(c, "error", "out of memory");
        return;
    }
    LOG_INFO("Pairing code of \"%s\" open for %ld s", t.nombre, segundos);
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"pair\":");
    json_put_string(&b, t.nombre);
    json_buf_printf(&b, ",\"seconds\":%ld", segundos);
    krespuesta_enviar(c, &b);
}

// ============================================================================
// pair FP NONCE PROOF_C (la pasarela)
// ============================================================================

// El código de esta prueba, o NULL. Los mira todos, acierte o no, para que lo
// que tarda no diga nada.
static Codigo* buscar(const char* fp, const char* nonce, const char* prueba_c) {
    Codigo* encontrado = NULL;
    for (size_t i = 0; i < ABIERTOS_MAX; i++) {
        char buena[65];
        if (abiertos[i].token && prueba(&abiertos[i], "client", fp, nonce, NULL, buena) &&
            CRYPTO_memcmp(buena, prueba_c, 64) == 0) encontrado = &abiertos[i];
        explicit_bzero(buena, sizeof buena);
    }
    return encontrado;
}

// No se sabe para cuál era: cuenta para todos.
static void contar_fallo(void) {
    for (size_t i = 0; i < ABIERTOS_MAX; i++) {
        Codigo* k = &abiertos[i];
        if (!k->token || ++k->fallos < FALLOS_MAX) continue;
        LOG_WARN("The pairing code of \"%s\" was cancelled: %d wrong tries", k->nombre, FALLOS_MAX);
        soltar(k);
    }
}

void korden_pair(KConexionD* c, const KPeticion* p) {
    if (!kremota_de_pasarela(c, "pair")) return;
    c->cerrar = true;   // la conexión era solo para esto
    kemparejar_revisar(false);
    const char *fp = p->argv[1], *nonce = p->argv[2];
    bool bien_escrita = p->argc == 4 && es_hex64(fp) && es_hex64(nonce) && es_hex64(p->argv[3]);
    Codigo* k = bien_escrita ? buscar(fp, nonce, p->argv[3]) : NULL;
    if (bien_escrita && !k) contar_fallo();
    KTokenRemoto t;
    char err[256] = "", prueba_s[65];
    // El token pudo quitarse o caducar desde que se abrió el código.
    if (!k || kremota_token(k->token, &t, NULL, NULL, err, sizeof err) ||
        !prueba(k, "server", fp, nonce, k->token, prueba_s)) {
        if (k) soltar(k);
        LOG_WARN("Pairing refused%s%s", err[0] ? ": " : "", err);
        kresponder_error(c, "pair", "the code is wrong, was already used or expired");
        return;
    }
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"pair\":");
    json_put_string(&b, t.nombre);
    json_buf_puts(&b, ",\"token\":");
    json_put_string(&b, k->token);
    json_buf_puts(&b, ",\"proof\":");
    json_put_string(&b, prueba_s);
    json_buf_printf(&b, ",\"expires\":%lld", (long long)t.caduca);
    char equipo[KACCESO_EQUIPO_MAX];
    kaccesos_equipo(equipo);
    json_buf_puts(&b, ",\"computer\":");   // con qué nombre guardarlo allí
    json_put_string(&b, equipo);
    knombres_poner(t.nombre, k->pide);
    kpeticiones_gastar(k->token);   // si era de los ofrecidos, ya tiene dueño
    soltar(k);
    LOG_INFO("Paired \"%s\" (serial %lld) through the gateway", t.nombre, (long long)t.serie);
    krespuesta_enviar(c, &b);
}
