#ifndef KINTSUGI_DEMONIO_PASARELA_H
#define KINTSUGI_DEMONIO_PASARELA_H

/**
 * El usuario de la pasarela (kintsugi-gateway), el único que puede abrir
 * conexiones remotas en el demonio. Está en gateway.conf, que escribe
 * kintsugi-installer (gateway-setup) y lee kintsugid al arrancar:
 *
 *   # comentario
 *   gateway_user = kintsugi-gateway
 */

#include <stddef.h>
#include <sys/types.h>

#define KPASARELA_USUARIO "kintsugi-gateway"
#define KPASARELA_USUARIO_MAX 64

/** El uid de un usuario (nombre o número); -1 si no existe o es root. */
long kpasarela_uid(const char* usuario);

/**
 * Lee gateway.conf: 1 si dice un usuario, 0 si no hay archivo y -1 (con err)
 * si no se puede confiar en él: solo vale un archivo normal de `dueno` que los
 * demás no puedan escribir, sin nada que no se conozca.
 */
int kpasarela_conf_leer(const char* ruta, uid_t dueno, char usuario[KPASARELA_USUARIO_MAX], char* err, size_t err_size);

#endif
