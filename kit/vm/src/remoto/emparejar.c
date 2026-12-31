// Emparejar con un código: ver emparejar.h.
#define _GNU_SOURCE
#include "emparejar.h"
#include "remoto_interno.h"
#include "websocket.h"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEX       64      // 32 bytes en hexadecimal
#define TOKEN_MAX 4096

bool kremoto_codigo(const char* texto, char codigo[KCODIGO_LARGO + 1]) {
    size_t n = 0;
    for (const char* c = texto ? texto : ""; *c; c++) {
        if (*c == '-' || *c == ' ' || *c == '\t' || *c == '\r' || *c == '\n') continue;
        char m = *c >= 'a' && *c <= 'z' ? (char)(*c - 'a' + 'A') : *c;
        if (n == KCODIGO_LARGO || !strchr(KCODIGO_LETRAS, m)) {
            n = 0;
            break;
        }
        codigo[n++] = m;
    }
    if (n == KCODIGO_LARGO) {
        codigo[n] = '\0';
        return true;
    }
    OPENSSL_cleanse(codigo, KCODIGO_LARGO + 1);
    return false;
}

static void a_hex(const unsigned char* b, char out[HEX + 1]) {
    for (int i = 0; i < HEX / 2; i++) snprintf(out + 2 * i, 3, "%02x", b[i]);
}

static bool hmac_hex(const char* codigo, const char* texto, char out[HEX + 1]) {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned n = 0;
    if (!HMAC(EVP_sha256(), codigo, KCODIGO_LARGO, (const unsigned char*)texto, strlen(texto), md, &n) || n != HEX / 2)
        return false;
    a_hex(md, out);
    OPENSSL_cleanse(md, sizeof md);
    return true;
}

// El texto de `"clave":"..."` en una respuesta de un solo nivel (malloc), o NULL. Con
// una barra dentro no vale: ni el token, ni la prueba ni el nombre la llevan.
static char* campo(const char* json, const char* clave) {
    char busca[24];
    snprintf(busca, sizeof busca, "\"%s\":\"", clave);
    const char* p = strstr(json, busca);
    if (!p) return NULL;
    p += strlen(busca);
    size_t n = strcspn(p, "\"\\");
    return p[n] == '"' ? strndup(p, n) : NULL;
}

static char* a_pem(X509* c) {
    BIO* b = BIO_new(BIO_s_mem());
    char* datos;
    char* pem = NULL;
    if (b && PEM_write_bio_X509(b, c) == 1) {
        long n = BIO_get_mem_data(b, &datos);
        pem = strndup(datos, (size_t)n);
    }
    BIO_free(b);
    return pem;
}

// ¿La respuesta es de quien conoce el código, y para este certificado y este NONCE?
static bool comprobar(const char* json, const char* codigo, const char* fp, const char* nonce, KEmparejado* out) {
    out->token = campo(json, "token");
    char* prueba = campo(json, "proof");
    size_t n = out->token ? strlen(out->token) : 0;
    bool ok = false;
    if (n > 0 && n <= TOKEN_MAX && ws_base64_valido(out->token, n) && prueba && strlen(prueba) == HEX) {
        char* texto = NULL;
        char mia[HEX + 1];
        ok = asprintf(&texto, "kintsugi-pair-1 server\n%s\n%s\n%s", fp, nonce, out->token) > 0 &&
             hmac_hex(codigo, texto, mia) && CRYPTO_memcmp(mia, prueba, HEX) == 0;
        free(texto);
    }
    free(prueba);
    return ok;
}

// Lo que diga aún no se sabe de quién es: solo se enseña, sin órdenes para la terminal.
// Una pasarela que no conoce la orden la toma por un token que no vale: `vieja`.
static void motivo(const char* respuesta, const char* vieja, char* err, size_t err_size) {
    if (strstr(respuesta, "\"error\":\"") && !strstr(respuesta, "\"code\":\"invalid_token\""))
        kremoto_error_de(respuesta, err, err_size);
    else snprintf(err, err_size, "%s", vieja);
    for (char* c = err; *c; c++)
        if ((unsigned char)*c < ' ' || *c == 0x7f) *c = ' ';
}

bool kremoto_pedir_codigo(const char* url, const char* nombre, int timeout_ms, int* segundos, char* err, size_t err_size) {
    X509* cert = NULL;
    if (timeout_ms <= 0) timeout_ms = 15000;
    KRemoto* r = kremoto_abrir_sin_cadena(url, timeout_ms, &cert, err, err_size);
    if (!r) return false;
    char texto[96];
    snprintf(texto, sizeof texto, "pair-request %.64s", nombre);
    char* respuesta = kremoto_pedir(r, texto, timeout_ms, err, err_size);
    bool ok = respuesta && strstr(respuesta, "\"ok\":true");
    if (ok) {
        const char* s = strstr(respuesta, "\"seconds\":");
        *segundos = s ? atoi(s + 10) : 0;
    } else if (respuesta) {
        motivo(respuesta, "that computer cannot be asked for a code yet: update Kintsugi there", err, err_size);
    }
    free(respuesta);
    X509_free(cert);
    kremoto_cerrar(r);
    return ok;
}

bool kremoto_emparejar(const char* url, const char codigo[KCODIGO_LARGO + 1], int timeout_ms, KEmparejado* out,
                       char* err, size_t err_size) {
    memset(out, 0, sizeof *out);
    X509* cert = NULL;
    if (timeout_ms <= 0) timeout_ms = 15000;
    KRemoto* r = kremoto_abrir_sin_cadena(url, timeout_ms, &cert, err, err_size);
    if (!r) return false;

    unsigned char md[EVP_MAX_MD_SIZE], azar[HEX / 2];
    unsigned n = 0;
    char fp[HEX + 1], nonce[HEX + 1], prueba[HEX + 1], texto[256];
    char* respuesta = NULL;
    bool ok = false;
    if (X509_digest(cert, EVP_sha256(), md, &n) != 1 || n != HEX / 2 || RAND_bytes(azar, sizeof azar) != 1) {
        snprintf(err, err_size, "cannot start the pairing (OpenSSL failed)");
        goto fin;
    }
    a_hex(md, fp);
    a_hex(azar, nonce);
    snprintf(texto, sizeof texto, "kintsugi-pair-1 client\n%s\n%s", fp, nonce);
    if (!hmac_hex(codigo, texto, prueba)) {
        snprintf(err, err_size, "cannot start the pairing (OpenSSL failed)");
        goto fin;
    }
    snprintf(texto, sizeof texto, "pair %s %s", nonce, prueba);
    respuesta = kremoto_pedir(r, texto, timeout_ms, err, err_size);
    if (!respuesta) goto fin;
    if (!strstr(respuesta, "\"ok\":true")) {
        motivo(respuesta, "that computer cannot connect with a code yet: update Kintsugi there", err, err_size);
        goto fin;
    }
    if (!comprobar(respuesta, codigo, fp, nonce, out)) {
        snprintf(err, err_size, "the other side could not prove that it knows the code: someone may be in the "
                 "middle. Nothing was saved");
        goto fin;
    }
    // Desde aquí se sabe que ese certificado es el de la pasarela, y lo demás viene por él.
    char* nombre = campo(respuesta, "pair");
    snprintf(out->nombre, sizeof out->nombre, "%s", nombre ? nombre : "");
    free(nombre);
    char* equipo = campo(respuesta, "computer");
    snprintf(out->equipo, sizeof out->equipo, "%s", equipo ? equipo : "");
    free(equipo);
    const char* caduca = strstr(respuesta, "\"expires\":");
    out->caduca = caduca ? strtoll(caduca + 10, NULL, 10) : 0;
    out->certificado = a_pem(cert);
    ok = out->certificado != NULL;
    if (!ok) snprintf(err, err_size, "out of memory");
fin:
    if (!ok) kremoto_emparejado_soltar(out);
    free(respuesta);
    X509_free(cert);
    kremoto_cerrar(r);
    return ok;
}

void kremoto_emparejado_soltar(KEmparejado* e) {
    free(e->token);
    free(e->certificado);
    memset(e, 0, sizeof *e);
}
