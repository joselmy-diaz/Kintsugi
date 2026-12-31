#ifndef KINTSUGI_DEMONIO_QUIEN_H
#define KINTSUGI_DEMONIO_QUIEN_H

// Quién pide algo a un módulo (quien.c) y el registro de lo que se hizo
// (auditoria.c). Un KQuien no cambia después de crearlo (solo `caducado`): lo leen varios hilos.

#include "demonio/token.h"
#include <stdatomic.h>

typedef enum { KQUIEN_USUARIO = 0, KQUIEN_REMOTO, KQUIEN_SCRIPT } KQuienTipo;

typedef struct KQuien {
    struct KQuien* anterior;      // quién llamó a quien llama, o NULL
    KQuienTipo tipo;
    char       nombre[KNOMBRE_MAX + 1];   // el usuario, el del token o el del script
    char       equipo[KNOMBRE_MAX + 1];   // remoto: cómo dice llamarse, o "". Se pone antes de compartirlo
    bool       todo;              // root
    atomic_bool caducado;         // sus permisos ya no son estos: no puede nada
    atomic_int refs;
    size_t     n;
    KPermiso   permisos[];
} KQuien;

/** Se queda una referencia de `anterior`. NULL si no hay memoria. */
KQuien* kquien_nuevo(KQuienTipo tipo, const char* nombre, bool todo,
                     const KPermiso* p, size_t n, KQuien* anterior);
KQuien* kquien_compartir(KQuien* q);
void    kquien_soltar(KQuien* q);
/** El primero de la cadena: quien empezó. */
const KQuien* kquien_primero(const KQuien* q);
/** NULL si pueden todos los de la cadena; si no, el primero que no puede. */
const KQuien* kquien_sin_permiso(const KQuien* q, const char* permiso, const char* objetivo);
/** ¿Ha caducado alguno de la cadena? */
bool    kquien_caducado(const KQuien* q);
/** {"name":...,"kind":...}, y "label" si el equipo dijo cómo se llama */
void    kquien_json(JsonBuf* b, const KQuien* q);
/** "remote.laptop", "user.ana", "script.home". */
void    kquien_texto(const KQuien* q, char* out, size_t size);

/**
 * Una línea en audit.log: quién, por qué módulo ("" si por ninguno), qué, sobre qué
 * y si se hizo; `motivo` (o "") dice por qué no. Desde cualquier hilo. false si no
 * se escribió porque ese ya lleva muchas negadas este minuto.
 */
bool    kauditar(const char* quien, const char* modulo, const char* accion, const char* objetivo,
                 bool hecho, const char* motivo);
/** Lo mismo con la hora en que pasó, si no es ahora. */
void    kauditar_hora(const char* hora, const char* quien, const char* modulo, const char* accion,
                      const char* objetivo, bool hecho, const char* motivo);
/** Cada segundo: apunta cuántas negadas no cupieron el minuto anterior. */
void    kauditoria_revisar(void);
/** Las últimas n líneas, como arreglo JSON. */
void    kauditoria_json(size_t n, JsonBuf* b);

#endif
