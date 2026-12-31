// base64, sin OpenSSL: también el de los tokens firmados del demonio (tests/test_base64.c
// lo compara con el de OpenSSL).
#ifndef KINTSUGI_UTILS_BASE64_H
#define KINTSUGI_UTILS_BASE64_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/** Los bytes en base64, terminado en '\0' (con malloc), o NULL sin memoria. */
static inline char* base64_encode(const void* data, size_t length) {
    static const char LETTERS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char* in = data;
    char* out = malloc((length + 2) / 3 * 4 + 1);
    if (!out) return NULL;
    size_t at = 0;
    for (size_t i = 0; i < length; i += 3) {
        unsigned b = (unsigned)in[i] << 16 | (i + 1 < length ? (unsigned)in[i + 1] << 8 : 0) | (i + 2 < length ? in[i + 2] : 0);
        out[at++] = LETTERS[b >> 18];
        out[at++] = LETTERS[b >> 12 & 63];
        out[at++] = i + 1 < length ? LETTERS[b >> 6 & 63] : '=';
        out[at++] = i + 2 < length ? LETTERS[b & 63] : '=';
    }
    out[at] = '\0';
    return out;
}

/** Los bytes de un base64 con sus '=' y sin espacios (con malloc), o NULL si no vale. */
static inline char* base64_decode(const char* text, size_t* length) {
    size_t n = strlen(text), at = 0;
    size_t pad = n && text[n - 1] == '=' ? (n > 1 && text[n - 2] == '=' ? 2 : 1) : 0;
    if (n % 4) return NULL;
    char* out = malloc(n / 4 * 3 + 1);
    if (!out) return NULL;
    unsigned bits = 0;
    for (size_t i = 0; i < n; i++) {
        char c = text[i];
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : c == '=' && i >= n - pad ? 0 : -1;
        if (v < 0) {
            free(out);
            return NULL;
        }
        bits = bits << 6 | (unsigned)v;
        if (i % 4 != 3) continue;
        out[at++] = (char)(bits >> 16);
        out[at++] = (char)(bits >> 8);
        out[at++] = (char)bits;
        bits = 0;
    }
    *length = at - pad;
    out[*length] = '\0';
    return out;
}

#endif // KINTSUGI_UTILS_BASE64_H
