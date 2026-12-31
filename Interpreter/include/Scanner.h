#ifndef SCANNER_H
#define SCANNER_H

#include <stdbool.h>
#include "DataCore.h"

// Tipos del Interpreter en la arena de DataCore (rango 32–63)
enum {
    TYPE_BLOCK = 32,
    TYPE_TOKEN = 33,
};

/**
 * Tokeniza `buffer` (un DcBuffer) y deja el array de tokens en
 * thisApp["tokens"]. Cada token es un TYPE_TOKEN (ver TokenClassifier.h).
 */
void scannerAr(KValue thisApp, KValue buffer);

#endif // SCANNER_H
