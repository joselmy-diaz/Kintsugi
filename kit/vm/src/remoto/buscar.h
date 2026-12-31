// Los equipos de esta red que se pueden emparejar ahora (`kintsugictl remote search`).
//
// Se pregunta por mDNS (RFC 6762) quién tiene `_kintsugi._tcp.local`. Contesta su
// pasarela, y solo si tiene un código abierto o acepta peticiones (announce.c de
// KintsugiGateway). Lo que se encuentra es solo una dirección a la que ir: cualquiera en
// la red puede contestar, y quién es de verdad lo demuestra el código al emparejar.
#ifndef KINTSUGI_BUSCAR_H
#define KINTSUGI_BUSCAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KBUSCAR_MAX 64
#define KBUSCAR_DIRECCIONES 4

typedef struct {
    char     nombre[64];                               // el del equipo: letras, cifras, '-', '_' y '.'
    char     id[17];                                   // el principio de la huella de su certificado, o ""
    char     direcciones[KBUSCAR_DIRECCIONES][16];     // IPv4, por donde contestó
    size_t   n;
    uint16_t puerto;
    bool     pide;                                     // enseña un código si se le pide
} KCercano;

/** Pregunta y espera respuestas `espera_ms`. Cuántos hay en out, o -1 con el motivo. */
int kbuscar_cercanos(KCercano out[KBUSCAR_MAX], int espera_ms, char* err, size_t err_size);

/** Lee una respuesta mDNS que llegó de `ip`. false si no es de una pasarela o está mal. */
bool kbuscar_leer(const uint8_t* d, size_t len, const char* ip, KCercano* out);

#endif
