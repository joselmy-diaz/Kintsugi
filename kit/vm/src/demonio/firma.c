// Firmar y verificar los tokens del demonio (Ed25519 de OpenSSL) y la clave
// de firma. Solo lo enlazan kintsugid y kintsugi-installer: la
// biblioteca de la VM (y así kintsugictl y kintsugiVm) no carga OpenSSL, que
// cuesta ~0,8 ms al arrancar. Lo demás de los tokens está en token.c.
#define _GNU_SOURCE
#include "demonio/token.h"
#include "utils/base64.h"
#include "utils/json.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

// ============================================================================
// Claves
// ============================================================================

bool kclave_crear_si_falta(const char* privada, const char* publica, char* err, size_t err_size) {
    if (access(privada, F_OK) == 0) return true;
    EVP_PKEY* key = NULL;
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    bool ok = ctx && EVP_PKEY_keygen_init(ctx) > 0 && EVP_PKEY_keygen(ctx, &key) > 0;
    EVP_PKEY_CTX_free(ctx);
    if (!ok) {
        ERR("could not create the signing key");
        return false;
    }
    char* pem_priv = NULL;
    char* pem_pub = NULL;
    size_t priv_len = 0, pub_len = 0;
    FILE* f = open_memstream(&pem_priv, &priv_len);
    ok = f && PEM_write_PrivateKey(f, key, NULL, NULL, 0, NULL, NULL);
    if (f) fclose(f);
    FILE* g = ok ? open_memstream(&pem_pub, &pub_len) : NULL;
    ok = ok && g && PEM_write_PUBKEY(g, key);
    if (g) fclose(g);
    EVP_PKEY_free(key);
    // La pública primero: si falla algo, no queda una privada sin pública.
    ok = ok && kescribir_atomico(publica, pem_pub, pub_len, 0644, err, err_size)
            && kescribir_atomico(privada, pem_priv, priv_len, 0600, err, err_size);
    if (pem_priv) {
        explicit_bzero(pem_priv, priv_len);
        free(pem_priv);
    }
    free(pem_pub);
    return ok;
}

static EVP_PKEY* cargar_clave(const char* ruta, bool privada, char* err, size_t err_size) {
    FILE* f = fopen(ruta, "re");
    if (!f) {
        ERR("%s: %s", ruta, strerror(errno));
        return NULL;
    }
    EVP_PKEY* key = privada ? PEM_read_PrivateKey(f, NULL, NULL, NULL) : PEM_read_PUBKEY(f, NULL, NULL, NULL);
    fclose(f);
    if (!key || EVP_PKEY_get_id(key) != EVP_PKEY_ED25519) {
        ERR("%s: not an Ed25519 key", ruta);
        EVP_PKEY_free(key);
        return NULL;
    }
    return key;
}

// ============================================================================
// Tokens
// ============================================================================

// Firma `cuerpo` con la clave privada: "cuerpo\ned25519:BASE64\n".
static char* firmar_texto(const char* cuerpo, const char* clave_privada, char* err, size_t err_size) {
    EVP_PKEY* key = cargar_clave(clave_privada, true, err, err_size);
    if (!key) return NULL;
    unsigned char firma[64];
    size_t firma_len = sizeof firma;
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    bool ok = md && EVP_DigestSignInit(md, NULL, NULL, NULL, key) > 0 &&
              EVP_DigestSign(md, firma, &firma_len, (const unsigned char*)cuerpo, strlen(cuerpo)) > 0;
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);
    if (!ok) {
        ERR("could not sign the token");
        return NULL;
    }
    char* b64 = base64_encode(firma, firma_len);
    JsonBuf out;
    json_buf_init(&out);
    json_buf_printf(&out, "%s\ned25519:%s\n", cuerpo, b64 ? b64 : "");
    free(b64);
    return json_buf_take(&out);
}

char* ktoken_firmar(const KToken* t, const char* clave_privada, char* err, size_t err_size) {
    char* cuerpo = ktoken_cuerpo(t);
    char* token = cuerpo ? firmar_texto(cuerpo, clave_privada, err, err_size) : NULL;
    free(cuerpo);
    return token;
}

// Comprueba la firma de la segunda línea sobre los bytes de la primera.
// Deja en *cuerpo_len el largo de la primera.
static bool verificar_firma(const char* contenido, size_t len, const char* clave_publica,
                            size_t* cuerpo_len_out, char* err, size_t err_size) {
    const char* fin_cuerpo = memchr(contenido, '\n', len);
    if (!fin_cuerpo) {
        ERR("the token has no signature");
        return false;
    }
    size_t cuerpo_len = (size_t)(fin_cuerpo - contenido);
    const char* firma_txt = fin_cuerpo + 1;
    size_t resto = len - cuerpo_len - 1;
    while (resto > 0 && (firma_txt[resto - 1] == '\n' || firma_txt[resto - 1] == '\r')) resto--;
    if (resto < 9 || strncmp(firma_txt, "ed25519:", 8) != 0) {
        ERR("the token signature is not ed25519");
        return false;
    }
    char* b64 = strndup(firma_txt + 8, resto - 8);
    size_t firma_len = 0;
    char* firma = b64 ? base64_decode(b64, &firma_len) : NULL;
    free(b64);
    if (!firma || firma_len != 64) {
        free(firma);
        ERR("the token signature is malformed");
        return false;
    }
    EVP_PKEY* key = cargar_clave(clave_publica, false, err, err_size);
    if (!key) {
        free(firma);
        return false;
    }
    EVP_MD_CTX* md = EVP_MD_CTX_new();
    bool valida = md && EVP_DigestVerifyInit(md, NULL, NULL, NULL, key) > 0 &&
                  EVP_DigestVerify(md, (const unsigned char*)firma, firma_len, (const unsigned char*)contenido, cuerpo_len) == 1;
    EVP_MD_CTX_free(md);
    EVP_PKEY_free(key);
    free(firma);
    if (!valida) {
        ERR("invalid signature (the token was changed or was not signed by this installation)");
        return false;
    }
    *cuerpo_len_out = cuerpo_len;
    return true;
}

bool ktoken_leer(const char* contenido, size_t len, const char* clave_publica,
                 KToken* out, char* err, size_t err_size) {
    memset(out, 0, sizeof *out);
    size_t n = 0;
    return verificar_firma(contenido, len, clave_publica, &n, err, err_size) &&
           ktoken_cuerpo_leer(contenido, n, out, err, err_size);
}

// ============================================================================
// Tokens remotos
// ============================================================================

char* ktoken_remoto_firmar(const KTokenRemoto* t, const char* clave_privada, char* err, size_t err_size) {
    char* cuerpo = ktoken_remoto_cuerpo(t);
    char* token = cuerpo ? firmar_texto(cuerpo, clave_privada, err, err_size) : NULL;
    free(cuerpo);
    return token;
}

bool ktoken_remoto_leer(const char* contenido, size_t len, const char* clave_publica,
                        KTokenRemoto* out, size_t* cuerpo_len, char* err, size_t err_size) {
    memset(out, 0, sizeof *out);
    size_t n = 0;
    if (len > KTOKEN_REMOTO_TEXTO_MAX) {
        ERR("the token is too long");
        return false;
    }
    if (!verificar_firma(contenido, len, clave_publica, &n, err, err_size)) return false;
    if (!ktoken_remoto_cuerpo_leer(contenido, n, out, err, err_size)) return false;
    if (cuerpo_len) *cuerpo_len = n;
    return true;
}
