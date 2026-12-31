#ifndef KINTSUGI_DEMONIO_CLIENTE_H
#define KINTSUGI_DEMONIO_CLIENTE_H

/**
 * Cliente del socket del demonio: una petición por línea y una respuesta en
 * una línea JSON. Lo usan kintsugictl y el plugin `daemon` de los scripts
 * que no están instalados.
 */

#include <stdbool.h>
#include <stddef.h>
#include "DataCore.h"

#define KPROTOCOLO_VERSION 1
#define KLINEA_MAX (1024 * 1024)

typedef enum {
    KCLI_OK = 0,
    KCLI_NO_HAY,        // el socket no existe o nadie escucha
    KCLI_SIN_PERMISO,   // no se puede abrir el socket
    KCLI_TIEMPO,        // no respondió a tiempo
    KCLI_ERROR,
} KCliError;

typedef struct {
    int    fd;
    char*  buf;
    size_t len;
    size_t cap;
    size_t late;   // respuestas que no llegaron a tiempo y aún pueden llegar
} KConexion;

/** Conecta (como mucho timeout_ms). NULL si falla; *motivo dice por qué. */
KConexion* kcliente_conectar(const char* ruta, int timeout_ms, KCliError* motivo,
                             char* err, size_t err_size);
void kcliente_cerrar(KConexion* c);
/** Envía una línea (le añade '\n'). false si no se pudo. */
bool kcliente_enviar(KConexion* c, const char* linea);
/** Siguiente línea (sin '\n'); NULL si se cerró o pasó el tiempo (timeout_ms < 0: sin límite). */
char* kcliente_linea(KConexion* c, int timeout_ms, KCliError* motivo);
/**
 * Envía una petición y lee la respuesta JSON. Devuelve el objeto (referencia
 * nueva) o KV_NULL con err relleno. Tras un KCLI_TIEMPO la conexión sigue
 * valiendo: la respuesta tardía se tira al pedir otra cosa.
 */
KValue kcliente_pedir(KConexion* c, const char* linea, int timeout_ms, KCliError* motivo,
                      char* err, size_t err_size);

/**
 * Sesión del proceso: una conexión compartida (con candado) que dura hasta
 * kcliente_sesion_cerrar. Mientras esté abierta, el demonio mantiene los
 * permisos concedidos a este proceso.
 */
bool   kcliente_sesion_abrir(KCliError* motivo, char* err, size_t err_size);
bool   kcliente_sesion_activa(void);
/** true si kcliente_sesion_abrir se intentó y no pudo conectar (sin demonio). */
bool   kcliente_sesion_fallida(void);
KValue kcliente_sesion_pedir(const char* linea, int timeout_ms, char* err, size_t err_size);
void   kcliente_sesion_cerrar(void);

/** Mensaje para las personas cuando no se puede hablar con el demonio. */
const char* kcliente_motivo_texto(KCliError motivo);

#endif
