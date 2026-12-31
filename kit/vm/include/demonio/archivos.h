#ifndef KINTSUGI_DEMONIO_ARCHIVOS_H
#define KINTSUGI_DEMONIO_ARCHIVOS_H

// Los archivos de una carpeta compartida, sin poder salir de ella (daemon.files).
//
// `raiz` es la carpeta compartida (absoluta) y `rel` lo de dentro ("" es ella misma). Todo se
// abre con openat2 desde la raíz, sin seguir ningún enlace: no se comprueba primero para abrir
// después, así que cambiar una carpeta por un enlace en medio no sirve de nada. Aquí no se miran
// permisos: eso es de quien llama. Todas dan false con el motivo, en inglés, en err.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "utils/json.h"

#define KARCHIVOS_TROZO   45000u         // lo más que se lee o escribe de una vez: en base64, 60000 (un mensaje, 64 KiB)
#define KARCHIVOS_PARTE   16             // letras de una escritura a medias

typedef struct {
    const char* raiz;
    const char* rel;
    bool        ocultos;   // ¿se llega a lo que empieza por punto?
} KRuta;

/** {"name","dir","link","size","modified","mode"}. */
bool karchivos_info(KRuta r, JsonBuf* b, char* err, size_t err_size);

/**
 * {"items":[...],"next":NOMBRE|null,"total":N}: por orden de nombre, lo que va detrás de
 * `despues` ("" para empezar) y cabe en un mensaje. Un nombre que no es UTF-8 no sale.
 */
bool karchivos_listar(KRuta r, const char* despues, JsonBuf* b, char* err, size_t err_size);

/** {"data":BASE64,"size":N,"stamp":TEXTO,"end":bool}. stamp cambia si cambia el archivo. */
bool karchivos_leer(KRuta r, int64_t desde, size_t cuanto, JsonBuf* b, char* err, size_t err_size);

/**
 * Un trozo de un archivo nuevo. `desde` 0 lo empieza, con la parte que se le dé o, si es "",
 * una al azar que deja en ella; después, tiene que ser lo que ya hay escrito. Nada se ve con su nombre hasta karchivos_acabar.
 */
bool karchivos_escribir(KRuta r, char parte[KARCHIVOS_PARTE + 1], int64_t desde, const void* datos, size_t n,
                        char* err, size_t err_size);
/**
 * Lo mismo con lo que haya en otro archivo compartido, sin que salga del equipo: hasta un tope por
 * llamada. {"part","at","size","stamp","done"}: se sigue desde `at` y al final se acaba.
 */
bool karchivos_copiar(KRuta de, KRuta a, char parte[KARCHIVOS_PARTE + 1], int64_t desde, JsonBuf* b,
                      char* err, size_t err_size);
/** Le pone su nombre. Sin `reemplazar`, falla si ya hay algo con él. */
bool karchivos_acabar(KRuta r, const char* parte, bool reemplazar, char* err, size_t err_size);
bool karchivos_descartar(KRuta r, const char* parte, char* err, size_t err_size);

bool karchivos_carpeta(KRuta r, char* err, size_t err_size);
/** Nunca reemplaza. Entre dos discos no se puede: se copia. */
bool karchivos_mover(KRuta de, KRuta a, char* err, size_t err_size);
/** Con lo de dentro, hasta un tope por llamada: *queda dice si hay que llamar otra vez. */
bool karchivos_quitar(KRuta r, bool* queda, char* err, size_t err_size);

#endif
