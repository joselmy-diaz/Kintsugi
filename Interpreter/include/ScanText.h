#ifndef SCAN_TEXT_H
#define SCAN_TEXT_H

// Lo que usan los dos escáneres, el de código y el de marcado.

#include <stdbool.h>
#include <stddef.h>

/** Texto que crece, sin límite de largo. Se empieza a ceros. */
typedef struct {
    char*  data;
    size_t len;
    size_t cap;
} Text;
/** Sin memoria, se pierde el carácter. */
void text_push(Text* t, char c);
void text_clear(Text* t);
void text_free(Text* t);
static inline const char* text_chars(const Text* t) { return t->data ? t->data : ""; }

/**
 * Código dentro de un texto o del marcado (${...}, {...}): sigue las
 * comillas, las plantillas y las llaves para saber cuál es la que cierra.
 * Se empieza con open[0] = lo que abrió ('{' o '`') y depth = 1.
 */
#define CODE_NESTING_MAX 64
typedef struct {
    char open[CODE_NESTING_MAX];
    int  depth;
    int  overflow;   // llaves de más, sin sitio en open
    bool escape;     // el anterior fue '\\' (en un texto)
    bool dollar;     // el anterior fue '$' (en una plantilla)
} CodeNesting;
/** Avanza un carácter: true si es el que cierra lo que se abrió. */
bool code_nesting_feed(CodeNesting* n, char c);

#endif // SCAN_TEXT_H
