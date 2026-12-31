#ifndef TOKEN_CLASSIFIER_H
#define TOKEN_CLASSIFIER_H

#include <stdbool.h>
#include "DataCore.h"
#include "Scanner.h"
#include "piece.h"

// Tipos de bloques (movido desde trieTree.h)
typedef enum {
    NO_BLOCK = 0,
    COMMENT_BLOCK = 1,
    MENTION_BLOCK = 2,
    NUMBER_BLOCK = 3,
    NUMBERF_BLOCK = 4,
    STRING_BLOCK = 5,
    CALL_BLOCK = 6,
    SYMBOL_BLOCK = 7,
    ARRAY_BLOCK = 8,
    CLAVE_VALOR_BLOCK = 9,
    TEMPLATE_BLOCK = 10,
    RADIX_BLOCK = 11,      // 0xff, 0b101
} BlockType;

/** Bloque del scanner (TYPE_BLOCK): cómo se abre y qué lo cierra. */
typedef struct {
    DcObjHeader obj;
    BlockType   typeB;
    const char* releases;   // cadena literal: no se libera
} Block;

/**
 * Token (TYPE_TOKEN, fase 14): la clase que ve el parser (TOKEN_* de Lemon)
 * y su valor (string, número, bool, null o KV_NULL para símbolos).
 */
typedef struct {
    DcObjHeader obj;
    int32_t     kind;
    KValue      value;   // con su referencia
    uint32_t    line;    // línea en su archivo (1...); 0 si no sale del texto
    uint16_t    file;    // índice de token_file_name
} Token;


KValue token_new(int kind, KValue value);   // retain de value
int    token_kind(KValue tok);              // 0 si no es un token
KValue token_value(KValue tok);             // prestado
const char* token_text(KValue tok);         // chars del valor string, o ""
uint32_t token_line(KValue tok);            // 0 si no se sabe
uint16_t token_file(KValue tok);

/**
 * Posición de los tokens nuevos: mientras se escanea `buffer` (un DcBuffer),
 * token_new les pone la línea en la que están (contando los saltos hasta lo
 * ya leído) y el archivo. Sin escanear, línea 0. Se anida: un escaneo dentro
 * de otro (las expresiones {...} del marcado) cuenta desde la línea de fuera
 * y es del mismo archivo. token_position_end recibe lo que devolvió begin.
 */
typedef struct {
    DcBuffer* buffer;
    size_t   counted;  // hasta aquí ya se contaron los saltos
    uint32_t line;     // saltos contados (más la base si es un escaneo de dentro)
    uint16_t file;
} TokenPosition;
TokenPosition token_position_begin(KValue buffer, const char* file);
void token_position_end(TokenPosition previous);
/** Copia de un token (los de las tablas son compartidos) con la posición actual. */
KValue token_at_position(KValue tok);
/** Un token nuevo con el sitio (archivo y línea) de `where`. */
KValue token_like(KValue where, int kind, KValue value);
/** Nombre del archivo con ese índice (NULL si no existe). */
const char* token_file_name(uint16_t index);

/**
 * Cómo se escribe el token en el código: ';', 'while', "texto", nombre...
 * Para los mensajes de error.
 */
const char* token_spelling(KValue tok, char* out, size_t size);

/**
 * Mensajes del compilador con su sitio:
 *
 *   ❌ app.pz:12: mensaje
 *      12 | la línea del código
 *
 * La ruta va relativa a la carpeta actual si está dentro. Sin sitio (un
 * token sin línea, la shell) queda "❌ mensaje". tok KV_NULL: el token que
 * se está compilando (token_report_here).
 */
typedef enum { TOKEN_REPORT_ERROR, TOKEN_REPORT_WARNING } TokenReport;
/** El token por el que va el compilador (prestado), o KV_NULL. */
KValue token_here(void);
void token_report(KValue tok, TokenReport kind, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
/** Avisos dados desde que empezó el proceso (para contarlos, restar). */
size_t token_report_warnings(void);
/** "app.pz:12: " (con el espacio) o "" si el token no tiene sitio. */
const char* token_where(KValue tok, char* out, size_t size);
/** El token por el que va el compilador (para los errores que no tienen uno a mano). */
void token_report_here(KValue tok);

/** El bloque, o NULL si v no es un TYPE_BLOCK. */
const Block* block_get(KValue v);

/** Crea las tablas de símbolos y palabras clave (una vez). false: sin memoria. */
bool token_tables_init(void);
/** Token o bloque del símbolo más largo (4, 3, 2 o 1 caracteres). Prestado. */
KValue token_search(const char* s, int* consumed);
/** Token de la palabra clave, o KV_NULL. Prestado. */
KValue keyword_search(const char* identifier);

#endif // TOKEN_CLASSIFIER_H
