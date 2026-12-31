// Emparejarse con el demonio de otra máquina con un código (`kintsugictl remote pair`
// allí): se consiguen su token y el certificado de su pasarela sin copiarlos a mano.
//
//   K        los 16 caracteres del código
//   FP       SHA-256 del certificado que enseña la pasarela, en hexadecimal
//   -> pair NONCE HMAC(K, "kintsugi-pair-1 client\n" FP "\n" NONCE)
//   <- {"ok":true,"pair","token","proof","expires"}
//      proof = HMAC(K, "kintsugi-pair-1 server\n" FP "\n" NONCE "\n" token)
//
// El código no sale de aquí. Quien se ponga en medio enseña otro certificado: su FP
// no es el de la pasarela, y ni el demonio acepta la prueba ni se acepta la suya.
#ifndef KINTSUGI_EMPAREJAR_H
#define KINTSUGI_EMPAREJAR_H

#include <stdbool.h>
#include <stddef.h>
#include "demonio/codigo.h"


typedef struct {
    char*     token;
    char*     certificado;   // PEM
    char      nombre[65];    // el del token en la otra máquina
    char      equipo[65];    // cómo se llama la otra máquina, o ""
    long long caduca;
} KEmparejado;

/**
 * Quita `-` y espacios y pasa a mayúsculas. false si no quedan 16 caracteres del
 * alfabeto de los códigos (sin 0, O, 1 ni I).
 */
bool kremoto_codigo(const char* texto, char codigo[KCODIGO_LARGO + 1]);

/**
 * Empareja con la pasarela de `url` (solo wss://). true con *out relleno solo si la
 * otra parte demostró que conoce el código; si no, el motivo en err.
 */
bool kremoto_emparejar(const char* url, const char codigo[KCODIGO_LARGO + 1], int timeout_ms, KEmparejado* out,
                       char* err, size_t err_size);

/**
 * Pide a la pasarela de `url` que ese equipo enseñe un código en su pantalla. `nombre`: el que
 * se verá allí. true con los segundos que dura; el código no viene aquí, hay que leerlo.
 */
bool kremoto_pedir_codigo(const char* url, const char* nombre, int timeout_ms, int* segundos, char* err, size_t err_size);

void kremoto_emparejado_soltar(KEmparejado* e);

#endif
