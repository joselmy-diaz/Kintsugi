// WebSocket mínimo (RFC 6455) para el cliente de kintsugi-gateway (remoto.c): lo
// justo para mandar líneas del protocolo del demonio. Sin extensiones ni
// subprotocolos. Funciones puras (sin sockets). El lado del servidor está en
// la pasarela.
#ifndef KINTSUGI_REMOTO_WEBSOCKET_H
#define KINTSUGI_REMOTO_WEBSOCKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WS_CABECERA_MAX (8u * 1024)     // la respuesta HTTP entera
#define WS_MENSAJE_MAX  (64u * 1024)    // una orden para el demonio

enum {
    WS_CONTINUA = 0x0,
    WS_TEXTO = 0x1,
    WS_BINARIO = 0x2,
    WS_CIERRE = 0x8,
    WS_PING = 0x9,
    WS_PONG = 0xA,
};

typedef struct {
    bool     fin;
    int      opcode;
    size_t   cabecera;    // bytes de la cabecera de la trama
    uint64_t largo;       // bytes de datos
} WsTrama;

/**
 * Lee la cabecera de una trama del servidor. Devuelve 1 si está entera (y los
 * datos caben: cabecera + largo <= len), 0 si faltan bytes, o un código de cierre
 * negativo si no vale: -1002 (protocolo; enmascarada, por ejemplo) o -1009
 * (más de `max` bytes de datos).
 */
int ws_trama_leer(const uint8_t* datos, size_t len, uint64_t max, WsTrama* out);

/**
 * Lo que responde el servidor a la petición del cliente:
 * "HTTP/1.1 101", Upgrade: websocket, Connection: upgrade y
 * Sec-WebSocket-Accept de `clave`. Devuelve el largo de la cabecera si está
 * entera y vale, 0 si faltan bytes y -1 si no vale. En `estado` deja el
 * código HTTP (0 si no se pudo leer), para decir por qué no.
 */
long ws_respuesta_leer(const char* datos, size_t len, const char* clave, int* estado);

/** ¿Es UTF-8 válido? (los mensajes de texto tienen que serlo: si no, 1007). */
bool ws_utf8_valido(const uint8_t* s, size_t len);

/** ¿Es base64 (A-Z a-z 0-9 + / y '=' al final)? Así se reconoce un token. */
bool ws_base64_valido(const char* s, size_t len);

/**
 * Una orden para el demonio: una línea sin \r, \n ni \0 y de hasta `max`
 * bytes, para que no se pueda colar otra.
 */
bool ws_linea_valida(const uint8_t* s, size_t len, size_t max);

#endif
