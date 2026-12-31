// El texto de las directivas !#: qué piden, sin hacerlo.
#include "internal.h"
#include <ctype.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Texto que sigue a la palabra de una directiva ("export a, b" -> "a, b"), o
// NULL si la directiva es otra.
const char* directive_rest(const char* text, const char* word) {
    while (isspace((unsigned char)*text)) text++;
    size_t n = strlen(word);
    if (strncmp(text, word, n) != 0) return NULL;
    char next = text[n];
    if (next && !isspace((unsigned char)next) && next != '"' && next != '\'') return NULL;
    text += n;
    while (isspace((unsigned char)*text)) text++;
    return text;
}

// ============================================================================
// Directivas:  include "ruta"   |   import "ruta" [in nombre]
// ============================================================================

// 1 = include/import válido, 0 = otra directiva, -1 = mal escrita.
int parse_directive(const char* text, ModDirective* d) {
    const char* p = text;
    while (isspace((unsigned char)*p)) p++;
    size_t word;
    if (strncmp(p, "include", 7) == 0) { d->is_import = false; word = 7; }
    else if (strncmp(p, "import", 6) == 0) { d->is_import = true; word = 6; }
    else return 0;
    p += word;
    if (*p && !isspace((unsigned char)*p) && *p != '"' && *p != '\'') return 0;
    while (isspace((unsigned char)*p)) p++;

    if (*p != '"' && *p != '\'') return -1;
    char quote = *p++;
    const char* start = p;
    while (*p && *p != quote) p++;
    if (*p != quote || p == start || (size_t)(p - start) >= sizeof d->path) return -1;
    memcpy(d->path, start, (size_t)(p - start));
    d->path[p - start] = '\0';
    p++;

    while (isspace((unsigned char)*p)) p++;
    d->alias[0] = '\0';
    if (strncmp(p, "in", 2) == 0 && isspace((unsigned char)p[2])) {
        if (!d->is_import) return -1;
        p += 2;
        while (isspace((unsigned char)*p)) p++;
        size_t n = 0;
        while (p[n] && !isspace((unsigned char)p[n]) && p[n] != ';') n++;
        if (n == 0 || n >= sizeof d->alias) return -1;
        memcpy(d->alias, p, n);
        d->alias[n] = '\0';
        p += n;
        if (!is_identifier(d->alias)) return -1;
    } else if (d->is_import) {
        // Sin "in": el nombre del archivo sin extensión (util.pz -> util).
        char tmp[PATH_MAX];
        snprintf(tmp, sizeof tmp, "%s", d->path);
        snprintf(d->alias, sizeof d->alias, "%s", basename(tmp));
        char* dot = strchr(d->alias, '.');
        if (dot) *dot = '\0';
    }
    while (isspace((unsigned char)*p) || *p == ';') p++;
    if (*p) return -1;
    return 1;
}

static bool is_module_name(const char* s) {
    if (!s || !*s) return false;
    for (; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_' || *s == '-')) return false;
    return true;
}

// 1 = connect válido, 0 = otra directiva, -1 = mal escrita.
int parse_connect(const char* text, char* module, size_t module_size, char* alias, size_t alias_size) {
    const char* p = text;
    while (isspace((unsigned char)*p)) p++;
    if (strncmp(p, "connect", 7) != 0) return 0;
    p += 7;
    if (*p && !isspace((unsigned char)*p) && *p != '"' && *p != '\'') return 0;
    while (isspace((unsigned char)*p)) p++;
    if (*p != '"' && *p != '\'') return -1;
    char quote = *p++;
    const char* start = p;
    while (*p && *p != quote) p++;
    size_t n = (size_t)(p - start);
    if (*p != quote || n == 0 || n >= module_size) return -1;
    memcpy(module, start, n);
    module[n] = '\0';
    p++;
    while (isspace((unsigned char)*p)) p++;
    if (!(p[0] == 'i' && p[1] == 'n' && isspace((unsigned char)p[2]))) return -1;
    p += 2;
    while (isspace((unsigned char)*p)) p++;
    n = 0;
    while (p[n] && !isspace((unsigned char)p[n]) && p[n] != ';') n++;
    if (n == 0 || n >= alias_size) return -1;
    memcpy(alias, p, n);
    alias[n] = '\0';
    p += n;
    while (isspace((unsigned char)*p) || *p == ';') p++;
    size_t mlen = strlen(module);
    bool is_file = mlen > 3 && strcmp(module + mlen - 3, ".pz") == 0;
    return (*p || (!is_file && !is_module_name(module)) || !is_identifier(alias)) ? -1 : 1;
}

// !# export a, b for users: quién puede llamar a esas funciones cuando el módulo
// atiende a otros. "everyone", "users", "" si no lo dice, o NULL si está mal escrito.
const char* modules_export_audience(const char* text) {
    const char* rest = directive_rest(text, "export");
    while (rest && *rest) {
        rest += strspn(rest, " \t\r,;");
        size_t n = 0;
        while (isalnum((unsigned char)rest[n]) || rest[n] == '_') n++;
        if (n == 0) break;
        if (n != 3 || strncmp(rest, "for", 3) != 0) { rest += n; continue; }
        rest += 3 + strspn(rest + 3, " \t");
        static const char* const WHO[] = { "everyone", "users" };
        for (size_t i = 0; i < 2; i++) {
            size_t length = strlen(WHO[i]);
            if (strncmp(rest, WHO[i], length) != 0) continue;
            const char* end = rest + length + strspn(rest + length, " \t\r;");
            if (!*end || strncmp(end, "//", 2) == 0) return WHO[i];
        }
        return NULL;
    }
    return "";
}

// !# permission files.read "~/Photos" o computer: de un módulo que corre donde están
// los archivos, con el usuario de quien lo ejecuta (kintsugictl module), no en el demonio.
bool is_own_permission(const char* text) {
    while (isspace((unsigned char)*text)) text++;
    if (strncmp(text, "permission", 10) != 0 || !isspace((unsigned char)text[10])) return false;
    text += 10;
    while (isspace((unsigned char)*text)) text++;
    return strncmp(text, "files.", 6) == 0 || (strncmp(text, "computer", 8) == 0 && !isalnum((unsigned char)text[8]) && text[8] != '.');
}

bool directive_is(const char* text, const char* word) {
    while (isspace((unsigned char)*text)) text++;
    size_t n = strlen(word);
    return strncmp(text, word, n) == 0 && (isspace((unsigned char)text[n]) || !text[n] || text[n] == '"');
}

// El texto entre comillas de una directiva (\" y \\ valen dentro). Devuelve lo
// que hay detrás, o NULL si no está bien escrito, está vacío o no cabe.
const char* quoted_text(const char* p, char* out, size_t size) {
    while (isspace((unsigned char)*p)) p++;
    char quote = *p;
    if (quote != '"' && quote != '\'') return NULL;
    size_t n = 0;
    for (p++; *p && *p != quote; p++) {
        if (*p == '\\' && p[1]) p++;
        if (n + 1 >= size || iscntrl((unsigned char)*p)) return NULL;
        out[n++] = *p;
    }
    out[n] = '\0';
    if (*p != quote || n == 0) return NULL;
    p++;
    while (isspace((unsigned char)*p)) p++;
    return p;
}

// ¿No queda nada en la directiva, salvo un comentario?
bool directive_end(const char* p) { return p && (!*p || strncmp(p, "//", 2) == 0); }
