// Contar y saltar caracteres UTF-8 (no bytes: "año" tiene 3).
#ifndef KINTSUGI_ENGINE_UTF8_H
#define KINTSUGI_ENGINE_UTF8_H

#include <stddef.h>
#include <stdint.h>

// Caracteres de un texto.
static inline size_t utf8_count(const char* s, size_t len) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) n++;
    return n;
}

// Posición en bytes del carácter `index` (o len si se pasa).
static inline size_t utf8_offset(const char* s, size_t len, int64_t index) {
    size_t i = 0;
    for (int64_t n = 0; i < len && n < index; n++) {
        i++;
        while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    }
    return i;
}

#endif // KINTSUGI_ENGINE_UTF8_H
