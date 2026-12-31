// Leer lo que contesta la red al buscar equipos (kbuscar_leer): lo manda cualquiera.
#undef NDEBUG
#include "buscar.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define SERVICIO "\x09_kintsugi\4_tcp\5local\0"
#define REG(tipo, largo) "\0" tipo "\0\1\0\0\0\x0a\0" largo
// Como announce.c de KintsugiGateway: PTR, SRV y TXT.
static const char BUENA[] =
    "\0\0\x84\0\0\0\0\1\0\0\0\2"
    SERVICIO REG("\x0c", "\x19") "\2tv" SERVICIO
    "\2tv" SERVICIO REG("\x21", "\x10") "\0\0\0\0\x1d\x13" "\2tv" "\5local\0"
    "\2tv" SERVICIO REG("\x10", "\x1f") "\x13id=0123456789abcdef" "\x0arequests=1";

static bool leer(const uint8_t* d, size_t n, KCercano* c) { return kbuscar_leer(d, n, "192.0.2.7", c); }

int main(void) {
    KCercano c;
    uint8_t d[sizeof BUENA];
    const size_t n = sizeof BUENA - 1;
    memcpy(d, BUENA, n);
    assert(leer(d, n, &c));
    assert(!strcmp(c.nombre, "tv") && !strcmp(c.id, "0123456789abcdef") && c.puerto == 7443 && c.pide);
    assert(c.n == 1 && !strcmp(c.direcciones[0], "192.0.2.7"));
    // Cortada por cualquier sitio no vale, y no se lee de más (ASan).
    for (size_t i = 0; i < n; i++) {
        uint8_t corta[sizeof BUENA];
        memcpy(corta, BUENA, i);
        assert(!leer(corta, i, &c));
    }
    // Con cualquier byte cambiado: lo que diga, siempre limpio.
    for (size_t i = 0; i < n; i++)
        for (int v = 0; v < 256; v++) {
            memcpy(d, BUENA, n);
            d[i] = (uint8_t)v;
            if (!leer(d, n, &c)) continue;
            assert(c.puerto && c.nombre[0] && strlen(c.nombre) < sizeof c.nombre);
            for (const char* s = c.nombre; *s; s++) assert(strchr("abcdefghijklmnopqrstuvwxyz0123456789-_.", *s));
        }
    // Un nombre que salta a sí mismo, una pregunta y un nombre con órdenes para la terminal.
    assert(!leer((const uint8_t*)"\0\0\x84\0\0\0\0\1\0\0\0\0\xc0\x0c\0\x0c\0\1\0\0\0\0\0\0", 24, &c));
    memcpy(d, BUENA, n);
    d[2] = 0;
    assert(!leer(d, n, &c));
    for (size_t i = 0; i + 1 < n; i++)
        if (BUENA[i] == 't' && BUENA[i + 1] == 'v') d[i] = '\x1b';
    d[2] = 0x84;
    assert(!leer(d, n, &c));
    puts("ok");
    return 0;
}
