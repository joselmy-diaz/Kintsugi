#ifndef MARKUP_SCANNER_H
#define MARKUP_SCANNER_H

// Marcado dentro de los scripts .pz:
//
//   var vista = <column gap="8">
//       <text size={tam}>Hola {nombre}</text>
//       <button onClick={sumar}>Sumar</button>
//       <Tarjeta titulo="x"/>
//   </column>;
//
// El escáner de código llama aquí cuando un `<` seguido de una letra está
// donde empieza una expresión (después de `=`, `(`, `,`, `return`...). Se
// emiten tokens propios (TAG_OPEN, ATTR_NAME, MARKUP_TEXT, EXPR_OPEN...) y el
// código de los `{...}` se tokeniza con el escáner que se recibe, así que puede
// contener a su vez marcado.

#include <stdbool.h>
#include "DataCore.h"

/** El escáner de código (scannerAr): deja los tokens de `buffer` en thisApp["tokens"].
 *  Se recibe, para que este archivo no dependa de Scanner.c, que lo llama. */
typedef void (*CodeScanner)(KValue thisApp, KValue buffer);

/** true si un `<` después del último token de `tokens` abre marcado. */
bool markup_can_start(KValue tokens);

/**
 * Escanea un elemento completo. `first` es la primera letra del nombre de la
 * etiqueta (ya leída de `source`). Añade los tokens a `tokens`. Devuelve false
 * (y añade un token de error) si el marcado está mal formado.
 */
bool markup_scan_element(KValue tokens, KValue source, CodeScanner scan_code, char first);

/** <>...</>: varios elementos sin una caja. `prefix` es lo que ya se leyó de
 *  `source` detrás de `<>` (se mira antes que lo demás). */
bool markup_scan_fragment(KValue tokens, KValue source, CodeScanner scan_code, const char* prefix);

#endif
