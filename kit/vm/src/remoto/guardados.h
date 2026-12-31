// Las conexiones guardadas (`kintsugictl remote connect`): en
// ${XDG_CONFIG_HOME:-~/.config}/kintsugi/remotes/, NOMBRE.json {url, token, ca, expires} y
// NOMBRE.pem, el certificado. KINTSUGI_REMOTE=NOMBRE usa una. Carpeta 0700, archivos 0600.
//
// Lee JSON con DataCore: va en los plugins que lo usan (daemon y admin), no en kintsugi_remoto.
#ifndef KINTSUGI_REMOTO_GUARDADOS_H
#define KINTSUGI_REMOTO_GUARDADOS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char* url;
    char* token;
    char* ca;      // ruta del .pem, o "" (los certificados del sistema)
    long long caduca;   // 0: no se sabe
} KRemotoGuardado;

/** De 1 a 64 letras, dígitos, `.`, `_` y `-`, sin empezar por `.` ni `-`: no sale de la carpeta. */
bool kremoto_nombre_valido(const char* nombre);

/** ¿KINTSUGI_REMOTE es un nombre y no una dirección? */
bool kremoto_es_nombre(const char* texto);

/** ¿Hay algo guardado con ese nombre? (aunque no se pueda leer) */
bool kremoto_guardado_existe(const char* nombre);

/** Los nombres de las guardadas, por orden; el que llama libera cada uno y la lista. NULL y 0 si no hay. */
char** kremoto_guardados(size_t* n);

/** Lee una; false con el motivo en err. Se suelta con kremoto_guardado_soltar. */
bool kremoto_guardado_leer(const char* nombre, KRemotoGuardado* out, char* err, size_t err_size);
void kremoto_guardado_soltar(KRemotoGuardado* g);

/**
 * Guarda una, o la reemplaza. Cada archivo toma su nombre ya completo; el certificado,
 * antes. En `ca` (PATH_MAX) deja la ruta del .pem.
 */
bool kremoto_guardar(const char* nombre, const char* url, const char* token, const char* certificado,
                     long long caduca, char* ca, char* err, size_t err_size);

#endif
