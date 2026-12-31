#ifndef KINTSUGI_DEMONIO_CUENTAS_H
#define KINTSUGI_DEMONIO_CUENTAS_H

/**
 * Las cuentas de Linux de las personas de este equipo: las de /etc/passwd con un uid de persona. Solo se leen
 * archivos que puede ver cualquiera; las cambia kintsugi-installer (instalador_cuentas.c). Si una está apagada
 * solo lo sabe root, así que se apunta en access.json (`users_off`) al apagarla desde Kintsugi.
 *
 * En las pruebas el sistema es DATOS/root.
 */

#include "demonio/acceso.h"
#include "demonio/rutas.h"
#include "utils/json.h"
#include <sys/types.h>

#define KCUENTAS_MAX 256
#define KCUENTA_COMPLETO_MAX 129          // bytes del nombre completo y su final

typedef struct {
    char  nombre[KACCESO_CUENTA_MAX];
    char  completo[KCUENTA_COMPLETO_MAX];
    uid_t uid;
    bool  administra;                     // está en wheel o en sudo
    bool  corriente;                      // sus grupos no dan nada especial: se puede cambiar desde otro equipo
    bool  apagada;
} KCuenta;

/** De la a a la z, cifras, '_' y '-', hasta 32, y sin empezar por cifra ni '-'. */
bool   kcuenta_nombre_vale(const char* nombre);
/** La carpeta del sistema: "" o, en las pruebas, DATOS/root. */
void   kcuentas_sistema(const KRutas* r, char out[PATH_MAX]);
/** Las que hay (como mucho `max`); `a` dice cuáles están apagadas y puede ser NULL. */
size_t kcuentas_leer(const KRutas* r, const KAcceso* a, KCuenta* out, size_t max);
/** El grupo de los administradores de este equipo: "wheel", "sudo" o "". */
const char* kcuentas_grupo_admin(const KRutas* r);
/** [{"name","full_name","admin","ordinary","locked"}] */
void   kcuentas_json(const KRutas* r, const KAcceso* a, JsonBuf* b);

#endif
