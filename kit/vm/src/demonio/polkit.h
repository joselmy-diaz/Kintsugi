#ifndef KINTSUGI_DEMONIO_POLKIT_H
#define KINTSUGI_DEMONIO_POLKIT_H

/**
 * Autorización con polkit (CheckAuthorization por D-Bus del sistema).
 *
 * El sujeto es el proceso que habla con el demonio (unix-process: PID, hora
 * de inicio y usuario), así que polkit pregunta a ese proceso: en la terminal
 * con el pkttyagent que arranca kintsugictl, o con un agente gráfico.
 *
 * kpolkit_comprobar bloquea mientras el usuario escribe la contraseña: el
 * demonio la llama desde un hilo aparte.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

typedef enum {
    KAUT_SI = 0,
    KAUT_NO = 1,
    KAUT_ERROR = 2,
} KAut;

/** Acciones (ver kit/vm/org.kintsugi.daemon.policy.in). */
#define KACCION_VER            "org.kintsugi.view"
#define KACCION_CONTROLAR      "org.kintsugi.control"
#define KACCION_TEMPORAL       "org.kintsugi.temporary"
#define KACCION_TEMPORAL_ADMIN "org.kintsugi.temporary-admin"
#define KACCION_APP            "org.kintsugi.run"
#define KACCION_MEMORIA        "org.kintsugi.memory"

/**
 * Modo de prueba (solo con --data): no se usa polkit y la respuesta es
 * siempre "si" o "no". NULL vuelve a polkit.
 */
void kpolkit_modo_prueba(const char* respuesta);

/**
 * Pregunta a polkit. detalles: pares clave, valor terminados en NULL (se
 * muestran en el mensaje: $(script), $(permisos)). Si interactivo, polkit
 * puede pedir la contraseña.
 */
KAut kpolkit_comprobar(pid_t pid, uint64_t inicio, uid_t uid, const char* accion,
                       const char* const* detalles, bool interactivo,
                       char* err, size_t err_size);

/** Hora de inicio del proceso (campo 22 de /proc/PID/stat), 0 si no existe. */
uint64_t kproceso_inicio(pid_t pid);
/** PID del padre de un proceso (de /proc/PID/stat), o 0 si no se puede leer. */
pid_t kproceso_padre(pid_t pid);

/** Ruta del script de un proceso kintsugictl (de /proc/PID/cmdline), o "". */
void kproceso_script(pid_t pid, char* out, size_t size);

#endif
