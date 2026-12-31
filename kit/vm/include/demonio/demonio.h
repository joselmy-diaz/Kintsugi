#ifndef KINTSUGI_DEMONIO_H
#define KINTSUGI_DEMONIO_H

/**
 * El demonio es otro ejecutable, `kintsugid` (kit/vm/src/demonio/,
 * docs/implementation/vm-demonio.md). Esta biblioteca solo lleva lo que usa
 * quien está dentro o fuera de él: las rutas, los tokens, el cliente del
 * socket y este puente.
 *
 * El puente: los scripts instalados corren dentro de `kintsugid` y su plugin
 * `daemon` habla con el demonio sin pasar por el socket. Al arrancar,
 * `kintsugid` registra sus funciones (kdemonio_registrar); en cualquier
 * otro proceso no hay nada registrado y kdemonio_es_script da false.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct VM;

typedef struct {
    bool     (*es_script)(struct VM* vm);
    int      (*leer)(struct VM* vm, const char* clave, char** json, uint64_t* version,
                     char* err, size_t err_size);
    int      (*escribir)(struct VM* vm, const char* clave, const char* json, char* err, size_t err_size);
    int      (*borrar)(struct VM* vm, const char* clave, char* err, size_t err_size);
    uint64_t (*version_clave)(const char* clave);
    char*    (*valor_clave)(const char* clave);
    char*    (*scripts)(struct VM* vm, char* err, size_t err_size);
    char*    (*registro)(struct VM* vm, const char* nombre, size_t n, char* err, size_t err_size);
    char*    (*permisos)(struct VM* vm, char* err, size_t err_size);
    int      (*controlar)(struct VM* vm, const char* orden, const char* nombre, char* err, size_t err_size);
    char*    (*modulos)(struct VM* vm, char* err, size_t err_size);
    char*    (*quien)(struct VM* vm);
    int      (*permitido)(struct VM* vm, const char* permiso, const char* objetivo, char* err, size_t err_size);
    char*    (*archivos)(struct VM* vm, const char* encargo, char* err, size_t err_size);
    char*    (*sistema)(struct VM* vm, const char* que, char* err, size_t err_size);
    char*    (*pantalla)(struct VM* vm, const char* op, const char* app, char* err, size_t err_size);
    int      (*modulo)(struct VM* vm, const char* modulo, const char* variable, const char* funcion,
                       const char* args_json, char** json, char* codigo, size_t codigo_size,
                       char* err, size_t err_size);
} KDemonioLocal;

/** Solo `kintsugid`, antes de abrir plugins o crear VMs. NULL lo quita. */
void kdemonio_registrar(const KDemonioLocal* local);

// ---------------------------------------------------------------------------
// Para el plugin `daemon` (scripts instalados, que corren dentro)
// ---------------------------------------------------------------------------
// Todas devuelven 0 si fue bien; 1 si la clave no existe (leer); -1 con err relleno si no hay permiso o algo falla.

bool  kdemonio_es_script(struct VM* vm);
int   kdemonio_local_leer(struct VM* vm, const char* clave, char** json, uint64_t* version,
                          char* err, size_t err_size);
int   kdemonio_local_escribir(struct VM* vm, const char* clave, const char* json,
                              char* err, size_t err_size);
int   kdemonio_local_borrar(struct VM* vm, const char* clave, char* err, size_t err_size);
/**
 * Versión y valor (JSON, malloc; NULL si no existe) de una clave del estado
 * global, sin comprobar permisos: solo después de kdemonio_local_leer. Las
 * usa daemon.wait desde el hilo del servicio de esperas.
 */
uint64_t kdemonio_version_clave(const char* clave);
char*    kdemonio_valor_clave(const char* clave);
/** JSON con el estado de los scripts (necesita scripts.view). El que llama hace free. */
char* kdemonio_local_scripts(struct VM* vm, char* err, size_t err_size);
/**
 * Las últimas n líneas del registro de un script, o del demonio ("daemon"), y
 * los permisos de los instalados: JSON (arreglo) o NULL con err. Con scripts.view.
 */
char* kdemonio_local_registro(struct VM* vm, const char* nombre, size_t n, char* err, size_t err_size);
char* kdemonio_local_permisos(struct VM* vm, char* err, size_t err_size);
/**
 * orden: "start", "stop" o "reload" (con scripts.control sobre ese script). 0 si
 * queda pedido: el demonio lo hace enseguida, después de volver.
 */
int   kdemonio_local_controlar(struct VM* vm, const char* orden, const char* nombre, char* err, size_t err_size);
/** Quién hizo la llamada que atiende este módulo: {"name","kind"} (JSON, malloc), o NULL. */
char* kdemonio_local_quien(struct VM* vm);
/** 1 si pueden el script y quien lo llama; 0 si no; -1 con err. */
int   kdemonio_local_permitido(struct VM* vm, const char* permiso, const char* objetivo, char* err, size_t err_size);
/**
 * Un encargo sobre las carpetas compartidas (JSON; docs/implementation/vm-demonio.md, «Carpetas compartidas»): {"ok":true,"value"} o
 * {"ok":false,"error"} (JSON, malloc). NULL con err si no es un script del demonio.
 */
char* kdemonio_local_archivos(struct VM* vm, const char* encargo, char* err, size_t err_size);
/** Cómo está el equipo (demonio/sistema.h): JSON o NULL con err. Con system.view. */
char* kdemonio_local_sistema(struct VM* vm, const char* que, char* err, size_t err_size);
/** Una app en la pantalla: op "status", "show" o "clear". JSON (malloc) o NULL con err. Con screen.show sobre `app`. */
char* kdemonio_local_pantalla(struct VM* vm, const char* op, const char* app, char* err, size_t err_size);
/** Módulos del demonio (JSON {"modules":[...]}); no pide permisos. */
char* kdemonio_local_modulos(struct VM* vm, char* err, size_t err_size);
/**
 * Lee una variable exportada de un módulo (funcion == NULL) o llama a una
 * función exportada con args_json (arreglo JSON). 0 con *json (malloc) o -1
 * con err; codigo (si no es NULL) recibe el código de error (not_found...).
 */
int   kdemonio_local_modulo(struct VM* vm, const char* modulo, const char* variable, const char* funcion,
                            const char* args_json, char** json, char* codigo, size_t codigo_size,
                            char* err, size_t err_size);

#endif
