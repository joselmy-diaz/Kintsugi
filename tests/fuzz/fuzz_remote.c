// Lo que llega de una pasarela al cliente de C (kit/vm/src/remoto/): la
// respuesta HTTP 101 (con una clave fija) y sus tramas, de hasta 2 MiB.
#include <stdint.h>
#include "websocket.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    int estado;
    long cab = ws_respuesta_leer((const char*)data, size, "dGhlIHNhbXBsZSBub25jZQ==", &estado);
    size_t pos = cab > 0 ? (size_t)cab : 0;
    while (pos < size) {
        WsTrama t;
        if (ws_trama_leer(data + pos, size - pos, 2u * 1024 * 1024, &t) != 1) break;
        if (t.opcode == WS_TEXTO || t.opcode == WS_CONTINUA) ws_utf8_valido(data + pos + t.cabecera, (size_t)t.largo);
        pos += t.cabecera + (size_t)t.largo;
    }
    return 0;
}
