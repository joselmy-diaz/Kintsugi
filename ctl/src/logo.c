#include "logo.h"

#include "config.h"
#include "terminal.h"

#include <string.h>

// Las letras (docs/img/logo.txt). La costura de abajo se arma con la versión.
static const char* const LETTERS[] = {
    " _  __ _____ _   _ _______ _____ _    _  _____ _____",
    "| |/ /|_   _| \\ | |__   __/ ____| |  | |/ ____|_   _|",
    "| ' /   | | |  \\| |  | | | (___ | |  | | |  __  | |",
    "|  <    | | | . ` |  | |  \\___ \\| |  | | | |_ | | |",
    "| . \\  _| |_| |\\  |  | |  ____) | |__| | |__| |_| |_",
    "|_|\\_\\|_____|_| \\_|  |_| |_____/ \\____/ \\_____|_____|",
};

#define WIDTH 53
#define GOLD  "\x1b[38;5;178m"

void kintsugi_logo(FILE* f) {
    bool color = term_colores(f);
    const char* gold = color ? GOLD : "";
    const char* dim = color ? T_GRIS : "";
    const char* bold = color ? T_NEGRITA : "";
    const char* reset = color ? T_RESET : "";

    for (size_t i = 0; i < sizeof LETTERS / sizeof *LETTERS; i++)
        fprintf(f, "%s%s%s\n", gold, LETTERS[i], reset);

    // La costura: ======/\=====...=/\== v0.001 ==, con tres grietas reparadas.
    char seam[WIDTH + 1];
    memset(seam, '=', WIDTH);
    seam[0] = ' ';
    seam[WIDTH] = '\0';
    const int cracks[] = { 7, 24, 35 };
    for (size_t i = 0; i < sizeof cracks / sizeof *cracks; i++) {
        seam[cracks[i]] = '/';
        seam[cracks[i] + 1] = '\\';
    }
    char label[32];
    int n = snprintf(label, sizeof label, " v%s ", KINTSUGI_VERSION);
    int at = WIDTH - 2 - n;
    if (n > 0 && at > cracks[2] + 2) {
        fprintf(f, "%s%.*s%s%s%s%s%s%s\n", gold, at, seam, reset, bold, label, reset, gold, seam + at + n);
        fputs(reset, f);
    } else {
        fprintf(f, "%s%s%s %s%s%s\n", gold, seam, reset, bold, label, reset);
    }
    fprintf(f, " %sCódigo, interfaz y sistema, unidos con hilo de oro.%s\n", dim, reset);
}
// El logo de Kintsugi en texto (docs/img/logo.txt), con la versión en la
// costura de oro. Lo muestran --help y la shell.
#ifndef KINTSUGI_LOGO_H
#define KINTSUGI_LOGO_H

#include <stdio.h>

/** Escribe el logo en `f`, dorado si `f` es una terminal (y no hay NO_COLOR). */
void kintsugi_logo(FILE* f);

#endif
