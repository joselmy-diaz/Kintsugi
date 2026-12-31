#ifndef KINTSUGI_DEMONIO_TOKEN_H
#define KINTSUGI_DEMONIO_TOKEN_H

/**
 * Permisos y tokens firmados de los scripts instalados.
 *
 * Un token es un archivo de dos líneas:
 *
 *   {"version":1,"name":"tablero","sha256_pz":"…","sha256_kbc":"…",
 *    "permissions":[{"permission":"state.read","scope":"sensores.*"}],
 *    "installed":"2026-12-11T10:20:00","by":"joselmy","serial":3}
 *   ed25519:BASE64
 *
 * La segunda línea es la firma Ed25519 de los bytes exactos de la primera,
 * hecha con la clave privada (solo root). El demonio solo tiene la pública:
 * puede comprobar tokens pero no fabricarlos.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "utils/json.h"

#define KTOKEN_VERSION 1
#define KNOMBRE_MAX 64
#define KCLAVE_MAX 128
#define KPERMISO_MAX 32
#define KALCANCE_MAX 128
#define KPERMISOS_MAX 64

typedef struct {
    char permiso[KPERMISO_MAX];
    char alcance[KALCANCE_MAX];
} KPermiso;

typedef struct {
    char     nombre[KNOMBRE_MAX + 1];
    char     sha256_pz[65];
    char     sha256_kbc[65];
    KPermiso permisos[KPERMISOS_MAX];
    size_t   n_permisos;
    char     instalado[32];
    char     por[64];
    int64_t  serie;
} KToken;

// ---------------------------------------------------------------------------
// Nombres, claves y permisos
// ---------------------------------------------------------------------------

/** Nombre de script: [a-z0-9_-], de 1 a 64, sin empezar por '-'. */
bool knombre_valido(const char* nombre);
/**
 * Nombres que no puede tener un script instalado: su espacio propio
 * (NOMBRE.*) cubriría el de otros (tmp.PID.* de los procesos sin instalar) o
 * se confundiría con el registro del demonio (logs daemon).
 */
bool knombre_reservado(const char* nombre);
/** Clave del estado global: [A-Za-z0-9_.-], de 1 a 128. */
bool kclave_valida(const char* clave);
/** ¿Es una carpeta, absoluta y sin "..", comodines ni nada raro? "/" no vale. */
bool kcarpeta_valida(const char* carpeta);
/** ¿Es `ruta` esa carpeta o algo de dentro? Las dos ya revisadas. */
bool kcarpeta_dentro(const char* carpeta, const char* ruta);
/**
 * Comprueba un permiso y su alcance. Permisos: state.read, state.write,
 * state.delete (alcance: patrón de claves como "sensores.*" o "*"),
 * scripts.view y system.view (sin alcance), scripts.control, modules.use, screen.show, memory.read y
 * memory.write (patrón de nombres de script).
 */
bool kpermiso_valido(const char* permiso, const char* alcance, char* err, size_t err_size);
/**
 * Lo mismo para otro equipo (access.json): todos menos memory.*, y además `admin`, sin alcance, que
 * vale por todos los que otro equipo puede tener. Un script no lo puede pedir ni tener.
 */
#define KPERMISO_ADMIN "admin"
/** Abrir una terminal desde otro equipo (`kintsugictl access terminal on`). Tampoco lo pide un script. */
#define KPERMISO_TERMINAL "terminal.open"
#define KTERMINAL_MIN 2
#define KTERMINAL_COLUMNAS_MAX 500
#define KTERMINAL_FILAS_MAX 300
bool kpermiso_valido_remoto(const char* permiso, const char* alcance, char* err, size_t err_size);
/** Texto para las personas: "Read the global state". */
const char* kpermiso_descripcion(const char* permiso);
/** true si la lista da `permiso` sobre `objetivo` (clave o nombre de script). */
bool kpermiso_cubre(const KPermiso* lista, size_t n, const char* permiso, const char* objetivo);
/** Lee una lista de permisos (`remoto`: de otro equipo, con admin y sin memory.*); false si alguno no vale. *n queda con los leídos. */
bool kpermisos_leer(KValue lista, bool remoto, KPermiso out[KPERMISOS_MAX], size_t* n);
/** [{"permission": ..., "scope": ...}, ...]: en los tokens y en las respuestas del demonio. */
void kpermisos_json(JsonBuf* b, const KPermiso* p, size_t n);

// ---------------------------------------------------------------------------
// Hash y firma
// ---------------------------------------------------------------------------

void ksha256_hex(const void* data, size_t len, char out[65]);

/** Crea el par de claves si no existe la privada. */
bool kclave_crear_si_falta(const char* privada, const char* publica, char* err, size_t err_size);

/** El cuerpo JSON (una línea, sin firma). El que llama hace free. */
char* ktoken_cuerpo(const KToken* t);
/** Lee un cuerpo ya comprobado: para un token entero, ktoken_leer. */
bool ktoken_cuerpo_leer(const char* json, size_t len, KToken* out, char* err, size_t err_size);

/** Archivo de token completo (cuerpo + firma). El que llama hace free. */
char* ktoken_firmar(const KToken* t, const char* clave_privada, char* err, size_t err_size);

/**
 * Lee un token y comprueba la firma con la clave pública. Rellena *out.
 * No comprueba los hashes de los archivos (eso lo hace quien lo carga).
 */
bool ktoken_leer(const char* contenido, size_t len, const char* clave_publica,
                 KToken* out, char* err, size_t err_size);

// ---------------------------------------------------------------------------
// Tokens remotos (docs/implementation/web-y-movil.md, fase 3)
// ---------------------------------------------------------------------------
//
// Dan a una conexión que llega por la pasarela (kintsugi-gateway) los
// permisos del token y nada más. Mismo formato y misma clave que los de los
// scripts, con otros campos:
//
//   {"version":1,"kind":"remote","name":"phone","permissions":[...],
//    "expires":1797000000,"created":"2026-12-18T10:00:00","by":"ana","serial":7}
//   ed25519:BASE64
//
// Lo que se da a quien lo usa es el archivo entero en base64 (una línea).
// El demonio guarda solo el cuerpo (remote/NOMBRE.json, sin la firma: no
// sirve como credencial) y un token vale si su cuerpo es el guardado: quitar
// el archivo lo revoca, y volver a crearlo (otro serial) revoca las copias.

#define KTOKEN_REMOTO_MAX_S (366LL * 24 * 3600)   // caducidad: un año como mucho
#define KTOKEN_REMOTO_TEXTO_MAX (16u * 1024)

typedef struct {
    char     nombre[KNOMBRE_MAX + 1];
    KPermiso permisos[KPERMISOS_MAX];
    size_t   n_permisos;
    int64_t  caduca;          // segundos UNIX
    char     creado[32];
    char     por[64];
    int64_t  serie;
} KTokenRemoto;

/** El cuerpo JSON (una línea, sin firma). El que llama hace free. */
char* ktoken_remoto_cuerpo(const KTokenRemoto* t);
/** Lee un cuerpo (sin comprobar firma ni caducidad): para listar y comparar. */
bool  ktoken_remoto_cuerpo_leer(const char* json, size_t len, KTokenRemoto* out, char* err, size_t err_size);
/** Archivo completo (cuerpo + firma), como ktoken_firmar. El que llama hace free. */
char* ktoken_remoto_firmar(const KTokenRemoto* t, const char* clave_privada, char* err, size_t err_size);
/**
 * Lee un token remoto (el archivo, no el base64) y comprueba su firma. En
 * *cuerpo_len deja el largo de la primera línea (para compararla con la
 * guardada). No comprueba la caducidad ni si está revocado.
 */
bool  ktoken_remoto_leer(const char* contenido, size_t len, const char* clave_publica,
                         KTokenRemoto* out, size_t* cuerpo_len, char* err, size_t err_size);

/** Lee un archivo entero (máximo `max` bytes). El que llama hace free. */
char* kleer_archivo(const char* ruta, size_t max, size_t* len, char* err, size_t err_size);

/** Escribe en ruta.tmp y lo renombra (nunca queda a medias). */
bool kescribir_atomico(const char* ruta, const void* data, size_t len, unsigned modo,
                       char* err, size_t err_size);

#endif
