#ifndef KINTSUGI_DEMONIO_ESTADO_GLOBAL_H
#define KINTSUGI_DEMONIO_ESTADO_GLOBAL_H

/**
 * Estado global del demonio: claves con valores JSON que comparten los
 * scripts. Seguro entre hilos (los scripts del demonio lo usan desde los
 * workers del scheduler; los de fuera, por el socket desde el hilo
 * principal). Los valores se guardan como texto JSON, no como KValue, para
 * no mezclar los heaps de los hilos.
 *
 * Cada cambio sube un contador; la versión de una clave es el contador en
 * su último cambio (0 si no existe).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KEG_VALOR_MAX   (64 * 1024)
#define KEG_CLAVES_DUENO 1000
#define KEG_CLAVES_MAX  100000
// Arreglos y objetos uno dentro de otro. El lector de JSON admite 64 y el
// archivo guarda cada valor dentro de otros dos ({clave: {"v": valor}}).
#define KEG_NIVELES_MAX 62

typedef enum {
    KEG_OK = 0,
    KEG_NO_EXISTE,
    KEG_ERROR,
} KEgRes;

/**
 * Carga el archivo (si existe) y deja el estado listo. archivo puede ser NULL
 * (solo memoria). Uno dañado se aparta (ARCHIVO.corrupt-FECHA) y se recuperan
 * las claves que se puedan leer; si no se puede apartar, no se guarda encima.
 */
bool keg_iniciar(const char* archivo);
/** Guarda (si cambió) y libera todo. */
void keg_cerrar(void);
/** Escribe el archivo si hubo cambios desde la última vez. */
void keg_guardar_si_cambio(void);

/** *json: copia (free) del valor. */
KEgRes keg_leer(const char* clave, char** json, uint64_t* version);
KEgRes keg_escribir(const char* clave, const char* json, const char* dueno, char* err, size_t err_size);
KEgRes keg_borrar(const char* clave);
uint64_t keg_version(const char* clave);
/** Borra las claves de un dueño (los tmp.PID de un script sin instalar). */
void keg_borrar_dueno(const char* dueno);
size_t keg_cuenta(void);


/** Función a la que se llama (fuera del candado) después de cada cambio. */
void keg_set_aviso(void (*aviso)(void));

#endif
