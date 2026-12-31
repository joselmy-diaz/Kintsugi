// Lector de las directivas de un .pz (ver directives.h).
#define _GNU_SOURCE
#include "directives.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

// Una directiva nueva se añade aquí: con ella, el demonio ya no la rechaza.
static const struct {
    const char* name;
    KDirectivePlace place;
} DIRECTIVES[] = {
    { "permission", KDIRECTIVE_SCRIPT },  { "app", KDIRECTIVE_SCRIPT },     { "module", KDIRECTIVE_SCRIPT },
    { "export", KDIRECTIVE_SCRIPT },      { "charget", KDIRECTIVE_SCRIPT }, { "define", KDIRECTIVE_SCRIPT },
    { "include", KDIRECTIVE_FILES },      { "import", KDIRECTIVE_FILES },   { "connect", KDIRECTIVE_FILES },
    { "name", KDIRECTIVE_PROJECT },       { "icon", KDIRECTIVE_PROJECT },   { "files", KDIRECTIVE_PROJECT },
    { "dev", KDIRECTIVE_PROJECT },
};

static const char* skip_spaces(const char* p, const char* end) {
    while (p < end && isspace((unsigned char)*p)) p++;
    return p;
}

// El final de la palabra: un espacio, unas comillas o el final de la línea.
static const char* word_end(const char* p, const char* end) {
    while (p < end && !isspace((unsigned char)*p) && *p != '"' && *p != '\'') p++;
    return p;
}

static bool is_word(const char* p, const char* end, const char* word) {
    return (size_t)(end - p) == strlen(word) && memcmp(p, word, (size_t)(end - p)) == 0;
}

KDirectivePlace kdirective_place(const char* text, size_t length) {
    const char* end = text + length;
    text = skip_spaces(text, end);
    end = word_end(text, end);
    for (size_t i = 0; i < sizeof DIRECTIVES / sizeof *DIRECTIVES; i++)
        if (is_word(text, end, DIRECTIVES[i].name)) return DIRECTIVES[i].place;
    return KDIRECTIVE_UNKNOWN;
}

static void add_export(KDirectives* out, const char* name, size_t n) {
    if (n >= KDIRECTIVES_NAME_MAX || isdigit((unsigned char)*name)) return;
    for (size_t i = 0; i < out->n_exports; i++)
        if (strlen(out->exports[i]) == n && memcmp(out->exports[i], name, n) == 0) return;
    if (out->n_exports >= KDIRECTIVES_EXPORTS_MAX) {
        out->exports_cut = true;
        return;
    }
    memcpy(out->exports[out->n_exports], name, n);
    out->exports[out->n_exports++][n] = '\0';
}

// a, b, f [for "x"]: hasta lo primero que no sea un nombre (un comentario),
// como el compilador (strip_file_directives, modules/import.c). Lo de detrás no se exporta.
static void read_exports(KDirectives* out, const char* p, const char* end) {
    for (;;) {
        while (p < end && (isspace((unsigned char)*p) || *p == ',')) p++;
        const char* name = p;
        while (p < end && (isalnum((unsigned char)*p) || *p == '_')) p++;
        if (is_word(name, p, "for")) out->audience = true;
        if (p == name || is_word(name, p, "for")) return;
        add_export(out, name, (size_t)(p - name));
    }
}

static void read_directive(KDirectives* out, const char* p, const char* end) {
    p = skip_spaces(p, end);
    if (p == end) return;   // "!#" sola no declara nada
    const char* word = p;
    p = word_end(p, end);
    if (kdirective_place(word, (size_t)(end - word)) == KDIRECTIVE_UNKNOWN) {
        if (!out->unknown[0]) snprintf(out->unknown, sizeof out->unknown, "%.*s", (int)(p - word), word);
    } else if (is_word(word, p, "app")) {
        out->app = true;
    } else if (is_word(word, p, "module")) {
        // Con algo detrás no lo es (el compilador avisa), salvo un comentario.
        p = skip_spaces(p, end);
        if (p == end || (end - p >= 2 && p[0] == '/' && p[1] == '/')) out->module = true;
    } else if (is_word(word, p, "export")) {
        read_exports(out, p, end);
    }
}

void kdirectives_read(const char* text, size_t length, KDirectives* out) {
    memset(out, 0, sizeof *out);
    const char* end = text + length;
    bool comment = false;   // en un /* */ que empezó al principio de una línea
    for (const char* line = text; line < end;) {
        const char* line_end = memchr(line, '\n', (size_t)(end - line));
        if (!line_end) line_end = end;
        const char* p = skip_spaces(line, line_end);
        size_t n = (size_t)(line_end - p);
        // Lo comentado no declara nada (el compilador tampoco lo ve).
        if (!comment && n >= 2 && p[0] == '/' && p[1] == '*') {
            comment = true;
            p += 2;
        }
        if (comment) {
            if (memmem(p, (size_t)(line_end - p), "*/", 2)) comment = false;
        } else if (n >= 2 && ((p[0] == '!' && p[1] == '#') || (p[0] == '#' && p[1] == '!'))) {
            read_directive(out, p + 2, line_end);
        }
        line = line_end + 1;
    }
}
