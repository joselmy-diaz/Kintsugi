#ifndef KINTSUGI_DEMONIO_RUTAS_H
#define KINTSUGI_DEMONIO_RUTAS_H

/**
 * Rutas del demonio (ver docs/implementation/vm-demonio.md, "Carpetas").
 *
 * En el sistema: scripts de root en /var/lib/kintsugi/scripts, claves en
 * /etc/kintsugi, socket en /run/kintsugi. Con --data DIR (pruebas) todo va
 * dentro de DIR y no hace falta root.
 */

#include <limits.h>
#include <stdbool.h>

#ifndef KINTSUGI_DIR_DATOS
#define KINTSUGI_DIR_DATOS "/var/lib/kintsugi"
#endif
#ifndef KINTSUGI_DIR_CONF
#define KINTSUGI_DIR_CONF "/etc/kintsugi"
#endif
#ifndef KINTSUGI_DIR_RUN
#define KINTSUGI_DIR_RUN "/run/kintsugi"
#endif
#ifndef KINTSUGI_DIR_LOG
#define KINTSUGI_DIR_LOG "/var/log/kintsugi"
#endif

typedef struct {
    char datos[PATH_MAX];          // /var/lib/kintsugi
    char scripts[PATH_MAX];        // .pz, .kbc y .token (root)
    char remoto[PATH_MAX];         // tokens remotos: NOMBRE.json, el cuerpo sin firma (root)
    char acceso[PATH_MAX];         // access.json: qué puede cada equipo remoto (root; ver acceso.h)
    char estado[PATH_MAX];         // estado global y series (usuario kintsugi)
    char serie[PATH_MAX];          // contador de tokens (root)
    char run[PATH_MAX];            // carpeta del socket
    char socket[PATH_MAX];
    char log_dir[PATH_MAX];
    char registro[PATH_MAX];       // daemon.log
    char clave_privada[PATH_MAX];  // signing.key (solo root)
    char clave_publica[PATH_MAX];  // signing.pub
    char pasarela_conf[PATH_MAX];  // gateway.conf: el usuario de la pasarela (root; ver pasarela.h)
    char dispositivos_conf[PATH_MAX];  // devices.conf: si el demonio puede escribir en /dev (root; ver demonio.c)
    char pasarela_dir[PATH_MAX];   // su certificado y su clave: cert.pem y key.pem
    bool prueba;                   // --data: todo en una carpeta, sin root
} KRutas;

/** Rutas del sistema. */
void krutas_sistema(KRutas* r);
/** Todo dentro de dir (pruebas). false si dir es demasiado largo. */
bool krutas_datos(KRutas* r, const char* dir);
/** Socket al que se conectan los clientes: KINTSUGI_SOCKET o el del sistema. */
const char* krutas_socket_cliente(void);

#endif
