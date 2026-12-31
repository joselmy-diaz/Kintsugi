// El lector de directivas de un .pz (directives.h).
#include "directives.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;

static void check(const char* what, bool ok) {
    if (ok) return;
    printf("FAIL %s\n", what);
    fails++;
}

static KDirectives read_text(const char* text) {
    KDirectives d;
    kdirectives_read(text, strlen(text), &d);
    return d;
}

// "app", "module", "app module" o "", y la desconocida tras un "?".
static void expect(const char* text, const char* kind) {
    KDirectives d = read_text(text);
    char got[160];
    snprintf(got, sizeof got, "%s%s%s%s%s", d.app ? "app" : "", d.app && d.module ? " " : "", d.module ? "module" : "",
             d.unknown[0] ? "?" : "", d.unknown);
    if (strcmp(got, kind) == 0) return;
    printf("FAIL %s\n  expected \"%s\", got \"%s\"\n", text, kind, got);
    fails++;
}

static void expect_exports(const char* text, const char* names, bool audience) {
    KDirectives d = read_text(text);
    char got[512] = "";
    for (size_t i = 0; i < d.n_exports; i++) {
        if (i) strcat(got, " ");
        strcat(got, d.exports[i]);
    }
    if (strcmp(got, names) == 0 && d.audience == audience) return;
    printf("FAIL %s\n  expected \"%s\", got \"%s\" (audience %d)\n", text, names, got, d.audience);
    fails++;
}

int main(void) {
    expect("", "");
    expect("console.log(1);", "");
    expect("!# app", "app");
    expect("#! app\n", "app");               // para el compilador es lo mismo
    expect("  \t!#\tapp  // note\r\n", "app");
    expect("!#app\n", "app");
    expect("!# app\"x\"\n", "app");
    expect("!# module\n", "module");
    expect("!# module // note\n", "module");
    expect("!# module other\n", "");
    expect("!# app\n!# module\n", "app module");
    expect("console.log(1);\n!# module", "module");
    // Lo que no se entiende se dice; no se toma por otra cosa.
    expect("!# application\n", "?application");
    expect("!# app;\n", "?app;");
    expect("!# app/* x */\n", "?app/*");
    expect("!# App\n", "?App");
    expect("#!/usr/bin/env kintsugictl\n", "?/usr/bin/env");
    expect("!# aplicacion\n!# modulo\n", "?aplicacion");
    expect("!#\n!#   \n", "");
    expect("!# permission state.read \"a.*\"\n!# include \"x.pz\"\n!# name \"x\"\n!# define A 1\n", "");
    // Comentarios.
    expect("// !# app\n", "");
    expect("/* !# app */\n!# module\n", "module");
    expect("/*\n!# app\n!# nothing\n*/\n!# module\n", "module");
    expect("/* a */ !# app\n", "");

    expect_exports("!# export a, b\n!# export b c // d\n", "a b c", false);
    expect_exports("!# export read//nota, x\n", "read", false);
    expect_exports("!# export a; b\n", "a", false);
    expect_exports("!# export 1a, _b\n", "_b", false);
    expect_exports("!# export\n", "", false);
    expect_exports("!# export a for users\n!# export b\n", "a b", true);
    expect_exports("!# export former, a\n", "former a", false);

    // Un nombre demasiado largo no se corta: no se exporta.
    char text[4096] = "!# export ok, ";
    memset(text + strlen(text), 'x', KDIRECTIVES_NAME_MAX);
    expect_exports(text, "ok", false);
    size_t n = 0;
    n += (size_t)snprintf(text, sizeof text, "!# export");
    for (int i = 0; i <= KDIRECTIVES_EXPORTS_MAX; i++) n += (size_t)snprintf(text + n, sizeof text - n, " n%d", i);
    KDirectives d = read_text(text);
    check("more exports than fit", d.n_exports == KDIRECTIVES_EXPORTS_MAX && d.exports_cut);

    // Sin '\0' al final y con uno en medio: manda el largo.
    kdirectives_read("!# appX", 6, &d);
    check("the length rules", d.app && !d.unknown[0]);
    kdirectives_read("x\0\n!# app\n", 10, &d);
    check("a NUL does not end the text", d.app);

    check("place: script", kdirective_place(" export a", 9) == KDIRECTIVE_SCRIPT);
    check("place: files", kdirective_place("import \"x\"", 10) == KDIRECTIVE_FILES);
    check("place: project", kdirective_place("icon\"x\"", 7) == KDIRECTIVE_PROJECT);
    check("place: none", kdirective_place("iconx", 5) == KDIRECTIVE_UNKNOWN);
    if (!fails) printf("ok\n");
    return fails ? 1 : 0;
}
