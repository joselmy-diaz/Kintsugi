#include "terminal.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool term_colores(FILE* f) {
    if (getenv("NO_COLOR")) return false;
    const char* term = getenv("TERM");
    if (term && strcmp(term, "dumb") == 0) return false;
    return isatty(fileno(f));
}

const char* tc(const char* codigo) {
    static int colores = -1;
    if (colores < 0) colores = term_colores(stdout);
    return colores ? codigo : "";
}
