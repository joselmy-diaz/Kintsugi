// Los errores de sintaxis, con una pista.
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Lo que se escribe por costumbre de JavaScript y aquí no existe. La
// palabra suele ser el token anterior al que no encaja.
static const char* syntaxHint(Compiler* c, int kind, KValue token) {
    static const struct { const char* word; const char* hint; } hints[] = {
        { "finally", "there is no finally; put that code after the try/catch" },
        { "try", "write it as try { ... } catch (e) { ... }" },
        { "catch", "write it as try { ... } catch (e) { ... }" },
        { "throw", "write it as throw \"message\"; (it is a statement)" },
        { "delete", "use object = object.without(\"key\")" },
        { "switch", "write it as switch (value) { case 1: ...; default: ...; }" },
        { "case", "case only works inside switch (value) { ... }" },
        { "do", "there is no do/while; use while (true) { ... if (done) { break; } }" },
        { "typeof", "use type(x)" },
        { "async", "async is not needed: any function can use await" },
        { "import", "imports are directives: !# import \"./lib/util.pz\" in util" },
        { "export", "exports are directives: !# export name" },
    };
    if (c->tries > 0 && token_kind(token_here()) == TOKEN_RIGHT_BRACE)
        return "a try needs its catch: try { ... } catch (e) { ... }";
    const char* words[] = { token_text(token), token_text(token_here()) };
    for (int w = 0; w < 2; w++)
        for (size_t i = 0; i < sizeof hints / sizeof hints[0]; i++)
            if (strcmp(words[w], hints[i].word) == 0) return hints[i].hint;
    if (kind == TOKEN_CLASS || kind == TOKEN_NEW) return "there are no classes; use a function that returns an object";
    if (kind == TOKEN_THIS) return "there is no this; pass the object to the function";
    if (kind == TOKEN_ELLIPSIS) return "... only works inside [ ], { }, in the arguments of a call and in <Tag {...props}/>";
    if (kind == TOKEN_PLUS_PLUS || kind == TOKEN_MINUS_MINUS || token_kind(token_here()) == TOKEN_PLUS_PLUS ||
        token_kind(token_here()) == TOKEN_MINUS_MINUS)
        return "x++ and x-- only work as a statement: x++;";
    return NULL;
}

// token es el que no encaja; al final del archivo no hay (el sitio es el del último).
void syntaxError(Compiler* c, int kind, KValue token) {
    c->failed = true;
    if (kind == TOKEN_ERROR) return;   // el escáner ya lo dijo
    if (kind == 0 || kv_is_null(token)) {
        token_report(KV_NULL, TOKEN_REPORT_ERROR, "Syntax error: the file ends in the middle of something (a missing ')', ']' or '}'?)");
        return;
    }
    char near[96];
    token_spelling(token, near, sizeof near);
    const char* hint = syntaxHint(c, kind, token);
    token_report(token, TOKEN_REPORT_ERROR, "Syntax error near %s%s%s", near, hint ? ": " : "", hint ? hint : "");
}
