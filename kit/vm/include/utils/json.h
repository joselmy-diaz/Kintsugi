#ifndef KINTSUGI_JSON_H
#define KINTSUGI_JSON_H

/**
 * JSON pequeño para el demonio, sus clientes y los tokens.
 *
 * - JsonBuf: texto que crece (char* terminado en '\0').
 * - json_write: KValue a JSON (objetos de DataCore, arreglos, textos,
 *   números, booleanos y null; lo demás se escribe como null).
 * - json_parse: JSON a KValue (objetos como árboles de DataCore).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "DataCore.h"

typedef struct {
    char*  data;
    size_t len;
    size_t cap;
} JsonBuf;

void json_buf_init(JsonBuf* b);
void json_buf_free(JsonBuf* b);
/** Se queda con el texto (el que llama hace free) y deja el búfer vacío. */
char* json_buf_take(JsonBuf* b);
void json_buf_put(JsonBuf* b, const char* text, size_t len);
void json_buf_puts(JsonBuf* b, const char* text);
void json_buf_printf(JsonBuf* b, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

/** "texto" con las comillas y los escapes de JSON. */
void json_put_string(JsonBuf* b, const char* text);
/** Número como en JavaScript (124999875000, 0.5). */
void json_put_number(JsonBuf* b, double n);
void json_write(JsonBuf* b, KValue v);


/**
 * Lee un JSON completo. Devuelve true y deja en *out una referencia nueva;
 * si falla, rellena err (si no es NULL) y *out queda en KV_NULL.
 */
bool json_parse(const char* text, size_t len, KValue* out, char* err, size_t err_size);
/** Igual, para el JSON de un archivo: si falla, *line es la línea del error (1...). */
bool json_parse_line(const char* text, size_t len, KValue* out, char* err, size_t err_size, unsigned* line);

/** Ayudas para leer objetos ya parseados (prestados). */
const char* json_get_string(KValue obj, const char* key);
bool        json_get_int(KValue obj, const char* key, int64_t* out);

#endif /* KINTSUGI_JSON_H */
