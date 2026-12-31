// !# import de un archivo: su copia en el programa y los usos de nombre.x.
#include "internal.h"
#include "Preprocessor.h"
#include "logging.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MODULE_NAMES 255   // MAKE_OBJECT admite hasta 255 pares

// ----------------------------------------------------------------------------
// nombre.x de un archivo importado
// ----------------------------------------------------------------------------
//
// Datos de cada archivo importado (un árbol): file (la ruta como se escribió),
// id (el N de sus nombres ocultos $N$x), names (lo que da a otros: lo de su
// !# export, o todo si no tiene), all (todo lo que define) y, de un módulo de
// este equipo, own y guards (nombre -> la función que antes mira quién llama).
//
// lib.x se reescribe al compilar al nombre oculto ($N$x): siempre da el valor
// actual, aunque lo cambie una función del archivo, y no cuesta nada en la
// VM. Como con !# connect, sus datos solo cambian con sus funciones:
// lib.x = v es un error. lib solo, como valor, es un objeto con sus nombres.

static int import_id(KValue info) {
    return (int)kv_to_int64(dc_dict_get(info, "id"));
}

static const char* import_file(KValue info) {
    return dc_string_chars(dc_dict_get(info, "file"));
}

// El nombre con que se usa `member` desde fuera.
static const char* outside_name(KValue info, const char* member) {
    KValue guard = dc_dict_get(dc_dict_get(info, "guards"), member);
    return dc_is_string(guard) ? dc_string_chars(guard) : member;
}

static bool member_ok(KValue info, const char* alias, const char* member) {
    if (dc_dict_has(dc_dict_get(info, "names"), member)) return true;
    if (dc_dict_has(dc_dict_get(info, "all"), member))
        REPORT_ERROR("%s.%s: %s does not export \"%s\" (its  !# export  lists what other files can use)\n",
                alias, member, import_file(info), member);
    else
        REPORT_ERROR("%s.%s: %s does not define \"%s\"\n", alias, member, import_file(info), member);
    return false;
}

// Reescribe los usos de los archivos importados, menos en `done` (lo que viene de
// ellos). Devuelve un array nuevo, o KV_NULL si hay un error.
KValue rewrite_imports(KValue tokens, const Ranges* done, KValue imports) {
    uint32_t total = dc_array_len(tokens);
    KValue out = dc_array_new(total + 1);
    char hidden[512];
    size_t next = 0;
    for (uint32_t i = 0; i < total; i++) {
        KValue token = dc_array_get(tokens, i);
        token_report_here(token);
        int kind = token_kind(token);
        while (next < done->count && i >= done->at[next][1]) next++;
        if (dc_tree_size(imports) == 0 || (next < done->count && i >= done->at[next][0])) {
            dc_array_push(out, token);
            continue;
        }

        // <lib.Boton/>: la etiqueta de un componente del archivo (o bind={lib.name})
        if (kind == TOKEN_TAG_OPEN || kind == TOKEN_TAG_CLOSE || kind == TOKEN_BIND_PATH) {
            const char* tag = token_text(token);
            const char* dot = strchr(tag, '.');
            char first[128], member[256];
            KValue info = KV_NULL;
            if (dot && (size_t)(dot - tag) < sizeof first) {
                memcpy(first, tag, (size_t)(dot - tag));
                first[dot - tag] = '\0';
                info = dc_dict_get(imports, first);
            }
            if (kv_is_null(info)) {
                dc_array_push(out, token);
                continue;
            }
            snprintf(member, sizeof member, "%s", dot + 1);
            member[strcspn(member, ".")] = '\0';
            if (!member_ok(info, first, member)) goto fail;
            snprintf(hidden, sizeof hidden, "$%d$%s", import_id(info), dot + 1);
            push_token(out, kind, hidden);
            continue;
        }

        const char* alias = identifier_at(tokens, i);
        KValue info = alias ? dc_dict_get(imports, alias) : KV_NULL;
        int before = i > 0 ? kind_at(tokens, i - 1) : 0;
        if (kv_is_null(info) || before == TOKEN_DOT) {   // otro nombre, o x.lib
            dc_array_push(out, token);
            continue;
        }
        // {lib: 1}: una clave de objeto, no el archivo.
        if (kind_at(tokens, i + 1) == TOKEN_COLON && (before == TOKEN_LEFT_BRACE || before == TOKEN_COMMA)) {
            dc_array_push(out, token);
            continue;
        }
        if (before == TOKEN_VAR || before == TOKEN_LET || before == TOKEN_CONST || before == TOKEN_FUNCTION ||
            is_assign(kind_at(tokens, i + 1))) {
            // var lib = $mod$N; lo escribe el propio import.
            const char* value = identifier_at(tokens, i + 2);
            if (before == TOKEN_VAR && kind_at(tokens, i + 1) == TOKEN_ASSIGN && value &&
                strncmp(value, "$mod$", 5) == 0) {
                dc_array_push(out, token);
                continue;
            }
            REPORT_ERROR("'%s' is the name of the imported file %s; use another name\n",
                    alias, import_file(info));
            goto fail;
        }
        const char* member = kind_at(tokens, i + 1) == TOKEN_DOT ? identifier_at(tokens, i + 2) : NULL;
        if (!member) {                 // lib como valor: el objeto con sus nombres
            dc_array_push(out, token);
            continue;
        }
        if (!member_ok(info, alias, member)) goto fail;
        uint32_t after = i + 3;
        if (kind_at(tokens, after) != TOKEN_LEFT_PAREN && is_assign(kind_at(tokens, chain_end(tokens, after)))) {
            REPORT_ERROR("%s.%s%s = ...: the data of %s only changes through its functions "
                            "(call one, e.g. %s.set_%s(value))\n",
                    alias, member, is_assign(kind_at(tokens, after)) ? "" : "...", import_file(info), alias, member);
            goto fail;
        }
        if (dc_dict_has(info, "own") && kind_at(tokens, after) == TOKEN_LEFT_PAREN && !check_wait(tokens, i, alias, member)) goto fail;
        hidden_name(hidden, sizeof hidden, import_id(info), outside_name(info, member));
        push_token(out, TOKEN_IDENTIFIER, hidden);
        i += 2;
    }
    return out;
fail:
    dc_release(out);
    return KV_NULL;
}

// Las directivas que solo valen para el archivo instalado (!# module,
// !# export, !# app) no pasan al programa que lo importa. Deja en `exports`
// los nombres de su !# export, y en `audience` para quién son los que lo dicen (for
// users). KV_NULL si uno está mal escrito.
static KValue strip_file_directives(KValue tokens, KValue exports, KValue export_order, KValue audience,
                                    bool* has_export, bool* is_module) {
    KValue kept = dc_array_new(dc_array_len(tokens));
    *has_export = *is_module = false;
    for (uint32_t i = 0; i < dc_array_len(tokens); i++) {
        KValue token = dc_array_get(tokens, i);
        token_report_here(token);
        const char* text = token_kind(token) == TOKEN_COMPILER_DIRECTIVE ? token_text(token) : NULL;
        const char* rest = NULL;
        if (text && (rest = directive_rest(text, "export"))) {
            *has_export = true;
            if (!preprocessorCheckDirective(text)) {
                dc_release(kept);
                return KV_NULL;
            }
            KValue who = dc_string_new(modules_export_audience(text));
            // a, b [for users]
            while (*rest) {
                while (*rest == ',' || isspace((unsigned char)*rest)) rest++;
                size_t n = 0;
                while (rest[n] && (isalnum((unsigned char)rest[n]) || rest[n] == '_')) n++;
                if (n == 0) break;
                char name[128];
                if (n < sizeof name) {
                    memcpy(name, rest, n);
                    name[n] = '\0';
                    if (strcmp(name, "for") == 0) break;
                    if (!dc_dict_has(exports, name)) {
                        dc_dict_put(exports, name, KV_TRUE);
                        KValue v = dc_string_new(name);
                        dc_array_push(export_order, v);
                        dc_release(v);
                    }
                    if (dc_string_len(who) > 0) dc_dict_put(audience, name, who);
                }
                rest += n;
            }
            dc_release(who);
            continue;
        }
        if (text && directive_rest(text, "module")) {
            *is_module = true;
            continue;
        }
        if (text && directive_rest(text, "app")) continue;
        dc_array_push(kept, token);
    }
    return kept;
}

static void add_range(Ranges* r, uint32_t from, uint32_t to) {
    if (r->count == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 8;
        r->at = realloc(r->at, r->cap * sizeof *r->at);
    }
    r->at[r->count][0] = from;
    r->at[r->count++][1] = to;
}

static bool register_import(ModCtx* ctx, KValue imports, const char* alias, KValue info) {
    KValue previous = dc_dict_get(imports, alias);
    if (!kv_is_null(previous) && import_id(previous) != import_id(info)) {
        REPORT_ERROR("'%s' already names the imported file %s\n", alias, import_file(previous));
        return false;
    }
    if (dc_dict_has(ctx->connected, alias)) {
        REPORT_ERROR("'%s' is already connected to the module \"%s\"; use another name\n",
                alias, dc_string_chars(dc_dict_get(ctx->connected, alias)));
        return false;
    }
    dc_dict_put(imports, alias, info);
    return true;
}

// Lo de !# export ... for son funciones: una variable no se puede negar a nadie.
static bool audience_ok(KValue tokens, KValue audience, KValue order, const char* written) {
    for (uint32_t i = 0; i < dc_array_len(order); i++) {
        const char* name = dc_string_chars(dc_array_get(order, i));
        if (!dc_dict_has(audience, name)) continue;
        bool function = false;
        int depth = 0;
        for (uint32_t k = 0; k < dc_array_len(tokens) && !function; k++) {
            int kind = kind_at(tokens, k);
            if (kind == TOKEN_LEFT_BRACE) depth++;
            else if (kind == TOKEN_RIGHT_BRACE) depth--;
            function = depth == 0 && kind == TOKEN_FUNCTION && kind_at(tokens, k + 1) == TOKEN_IDENTIFIER && strcmp(identifier_at(tokens, k + 1), name) == 0;
        }
        if (function) continue;
        REPORT_ERROR("%s: !# export %s for %s: only a function can say who calls it\n", written, name, dc_string_chars(dc_dict_get(audience, name)));
        return false;
    }
    return true;
}

// Un módulo de este equipo dentro del programa: sin otro proceso delante, aquí se hace lo
// que haría kintsugictl module. Las carpetas de files.write existen antes de empezar, y lo
// que es for users lo mira una función suya, NOMBRE__users, que es la que se ve fuera.
static KValue add_served(KValue* tokens, KValue audience, KValue order, const char* path) {
    KValue guards = dc_tree_new(), text = dc_buffer_new(512);
    for (uint32_t i = 0; i < dc_array_len(*tokens); i++) {
        if (kind_at(*tokens, i) != TOKEN_COMPILER_DIRECTIVE) continue;
        const char* rest = directive_rest(token_text(dc_array_get(*tokens, i)), "permission");
        while (rest && isspace((unsigned char)*rest)) rest++;
        char folder[PATH_MAX], line[PATH_MAX + 80];
        if (!rest || strncmp(rest, "files.write", 11) != 0 || sscanf(rest + 11, " \"%4000[^\"\\]\"", folder) != 1) continue;
        int n = snprintf(line, sizeof line, "%sfs__own.mkdir(\"%s\");\n", dc_buffer_len(text) ? "" : "!# import \"fs\" in fs__own\n", folder);
        dc_buffer_write(text, line, (size_t)n);
    }
    for (uint32_t i = 0; i < dc_array_len(order); i++) {
        const char* name = dc_string_chars(dc_array_get(order, i));
        KValue who = dc_dict_get(audience, name);
        if (!dc_is_string(who) || strcmp(dc_string_chars(who), "users") != 0) continue;
        char line[512], guard[160];
        int n = snprintf(line, sizeof line, "%sfunction %s__users(...given) { accounts__users.check(); return %s(...given); }\n",
                         dc_tree_size(guards) ? "" : "!# import \"accounts\" in accounts__users\n", name, name);
        dc_buffer_write(text, line, (size_t)n);
        snprintf(guard, sizeof guard, "%s__users", name);
        KValue value = dc_string_new(guard);
        dc_dict_put(guards, name, value);
        dc_release(value);
    }
    KValue more = scan_text(text, path), all = dc_array_new(dc_array_len(*tokens) + 64);
    for (uint32_t i = 0; dc_is_array(more) && i < dc_array_len(more); i++) dc_array_push(all, dc_array_get(more, i));
    for (uint32_t i = 0; i < dc_array_len(*tokens); i++) {
        KValue token = dc_array_get(*tokens, i);   // sus permisos son para cuando corre aparte
        if (kind_at(*tokens, i) != TOKEN_COMPILER_DIRECTIVE || !is_own_permission(token_text(token))) dc_array_push(all, token);
    }
    dc_release(more);
    dc_release(*tokens);
    *tokens = all;
    dc_release(text);
    return guards;
}

bool import_module(ModCtx* ctx, const char* path, const char* written, const char* alias,
                          KValue out, KValue imports) {
    KValue known = dc_dict_get(ctx->modules, path);
    if (dc_is_dict(known)) {             // ya cargado: solo el nombre nuevo
        if (!register_import(ctx, imports, alias, known)) return false;
        char object[64];
        snprintf(object, sizeof object, "$mod$%d", import_id(known));
        emit_alias(out, alias, object);
        return true;
    }

    KValue raw = load_tokens(path);
    if (!dc_is_array(raw)) {
        REPORT_ERROR("import could not read %s\n", path);
        return false;
    }
    KValue exports = dc_tree_new();
    KValue export_order = dc_array_new(4);
    KValue audience = dc_tree_new(), guards = KV_NULL;
    bool has_export, is_module;
    const bool own = ctx->own_module;
    KValue tokens = strip_file_directives(raw, exports, export_order, audience, &has_export, &is_module);
    dc_release(raw);
    if (kv_is_null(tokens) || !audience_ok(tokens, audience, export_order, written)) {
        dc_release(tokens);
        dc_release(exports);
        dc_release(export_order);
        dc_release(audience);
        return false;
    }
    if (own) {
        ctx->own_module = is_module = false;
        guards = add_served(&tokens, audience, export_order, path);
    }
    dc_release(audience);
    // (kintsugictl module sí lo quiere dentro: lo ejecuta él, ctl/module.pz)
    if (is_module && !place_is_module())
        REPORT_WARNING("%s is a daemon module (!# module), but !# import copies it into this program:\n"
                        "   its data is not shared. To use the installed module write  !# connect \"%s\" in %s\n",
                written, written, alias);

    KValue module = dc_array_new(dc_array_len(tokens));
    KValue local = dc_tree_new();        // lo que importa este archivo
    const Ranges outer = ctx->imported;   // `module` es otra lista de tokens
    ctx->imported = (Ranges){ 0 };
    push_active(ctx, path);
    bool ok = expand_into(ctx, tokens, path, module, local);
    pop_active(ctx);
    dc_release(tokens);
    if (ok) {
        KValue rewritten = rewrite_imports(module, &ctx->imported, local);
        dc_release(module);
        module = rewritten;
        ok = !kv_is_null(module);
    }
    dc_release(local);
    free(ctx->imported.at);
    ctx->imported = outer;
    if (!ok) {
        dc_release(guards);
        dc_release(module);
        dc_release(exports);
        dc_release(export_order);
        return false;
    }

    int id = ++ctx->next_id;
    KValue names = dc_tree_new();
    KValue order = dc_array_new(8);
    collect_names(module, names, order);
    // Lo que da a otros: su !# export, o todo.
    KValue public = has_export ? exports : names;
    if (has_export) {
        for (uint32_t i = 0; i < dc_array_len(export_order); i++) {
            const char* key = dc_string_chars(dc_array_get(export_order, i));
            if (!dc_dict_has(names, key))
                REPORT_WARNING("%s exports \"%s\", but does not define it\n", written, key);
        }
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < dc_array_len(order); i++)
        count += dc_dict_has(public, dc_string_chars(dc_array_get(order, i)));
    if (count > MAX_MODULE_NAMES) {
        REPORT_ERROR("the file %s gives %u names to other files (at most %d)\n",
                path, count, MAX_MODULE_NAMES);
        dc_release(names);
        dc_release(order);
        dc_release(module);
        dc_release(exports);
        dc_release(export_order);
        dc_release(guards);
        return false;
    }
    rename_module(module, names, id);
    const uint32_t from = dc_array_len(out);
    for (uint32_t i = 0; i < dc_array_len(module); i++)
        dc_array_push(out, dc_array_get(module, i));
    dc_release(module);
    add_range(&ctx->imported, from, dc_array_len(out));

    KValue info = dc_tree_new();
    if (own) {
        dc_dict_put(info, "own", KV_TRUE);
        dc_dict_put(info, "guards", guards);
    }
    dc_release(guards);

    // var $mod$N = {nombre: $N$nombre, ...};   (lo que da a otros)
    char object[64], hidden[512];
    snprintf(object, sizeof object, "$mod$%d", id);
    push_token(out, TOKEN_VAR, NULL);
    push_token(out, TOKEN_IDENTIFIER, object);
    push_token(out, TOKEN_ASSIGN, NULL);
    push_token(out, TOKEN_LEFT_BRACE, NULL);
    bool first = true;
    for (uint32_t i = 0; i < dc_array_len(order); i++) {
        const char* name = dc_string_chars(dc_array_get(order, i));
        if (!dc_dict_has(public, name)) continue;
        hidden_name(hidden, sizeof hidden, id, outside_name(info, name));
        if (!first) push_token(out, TOKEN_COMMA, NULL);
        first = false;
        push_token(out, TOKEN_IDENTIFIER, name);
        push_token(out, TOKEN_COLON, NULL);
        push_token(out, TOKEN_IDENTIFIER, hidden);
    }
    push_token(out, TOKEN_RIGHT_BRACE, NULL);
    push_token(out, TOKEN_SEMICOLON, NULL);

    KValue text = dc_string_new(written);
    dc_dict_put(info, "file", text);
    dc_release(text);
    dc_dict_put(info, "id", kv_int(id));
    dc_dict_put(info, "names", public);
    dc_dict_put(info, "all", names);
    dc_dict_put(ctx->modules, path, info);
    dc_release(names);
    dc_release(order);
    dc_release(exports);
    dc_release(export_order);
    LOG_INFO("📦 import: %s in %s gives %u name%s%s (a private copy; %s.x is always the current value)",
             written, alias, count, count == 1 ? "" : "s", has_export ? " (its !# export)" : "", alias);

    ok = register_import(ctx, imports, alias, info);
    dc_release(info);
    if (ok) emit_alias(out, alias, object);
    return ok;
}
