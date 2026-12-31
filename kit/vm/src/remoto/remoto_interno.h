// Lo que remoto.c les da a emparejar.c y a terminal.c, y a nadie más.
#ifndef KINTSUGI_REMOTO_INTERNO_H
#define KINTSUGI_REMOTO_INTERNO_H

#include <openssl/x509.h>
#include "remoto.h"

/**
 * Conecta por wss:// sin comprobar quién firma el certificado (sí que es de esa
 * dirección) y lo deja en *certificado, para liberarlo con X509_free. Con esta
 * conexión, kremoto_pedir solo manda `pair ...` y `pair-request ...`.
 */
KRemoto* kremoto_abrir_sin_cadena(const char* url, int timeout_ms, X509** certificado, char* err, size_t err_size);

// Una conexión en la que el demonio manda sin que se le pida (terminal.c).
int  kremoto_fd(const KRemoto* r);
/** Manda una orden sin esperar respuesta. */
bool kremoto_mandar(KRemoto* r, const char* linea, char* err, size_t err_size);
/** Un ping: la pasarela no cierra por callada, y su respuesta dice que sigue ahí. */
bool kremoto_latido(KRemoto* r, char* err, size_t err_size);
/** El siguiente mensaje, sin esperar: 1 y *json (malloc), 0 si aún no hay ninguno entero, -1 si se cortó. */
int  kremoto_siguiente(KRemoto* r, char** json, char* err, size_t err_size);

/** El mensaje de error de una respuesta {"ok":false,...,"error":"..."}. */
void kremoto_error_de(const char* json, char* err, size_t err_size);

#endif
