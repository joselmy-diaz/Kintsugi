// Recorre los archivos del programa: include, import, connect y project.pz.
#include "internal.h"
#include "Preprocessor.h"
#include "Sugar.h"
#include <ctype.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool is_active(ModCtx* ctx, const char* path) {
    for (uint32_t i = 0; i < dc_array_len(ctx->active); i++)
        if (strcmp(dc_string_chars(dc_array_get(ctx->active, i)), path) == 0) return true;
    return false;
}

void push_active(ModCtx* ctx, const char* path) {
    KValue s = dc_string_new(path);
    dc_array_push(ctx->active, s);
    dc_release(s);
}

void pop_active(ModCtx* ctx) {
    dc_release(dc_array_pop(ctx->active));
}

// ============================================================================
// include y expansión
// ============================================================================

static bool include_file(ModCtx* ctx, const char* path, KValue out, KValue imports) {
    if (dc_dict_has(ctx->included, path)) return true;   // ya incluido
    KValue tokens = load_tokens(path);
    if (!dc_is_array(tokens)) {
        REPORT_ERROR("include could not read %s\n", path);
        return false;
    }
    dc_dict_put(ctx->included, path, KV_TRUE);
    push_active(ctx, path);
    bool ok = expand_into(ctx, tokens, path, out, imports);
    pop_active(ctx);
    dc_release(tokens);
    return ok;
}

static bool expand_tokens(ModCtx* ctx, KValue tokens, const char* source, KValue out, KValue imports);

bool expand_into(ModCtx* ctx, KValue tokens, const char* source, KValue out, KValue imports) {
    KValue own = plugin_pass(tokens, source);
    if (kv_is_null(own)) return false;
    bool ok = expand_tokens(ctx, own, source, out, imports);
    dc_release(own);
    return ok;
}

static bool expand_tokens(ModCtx* ctx, KValue tokens, const char* source, KValue out, KValue imports) {
    uint32_t n = dc_array_len(tokens);
    for (uint32_t i = 0; i < n; i++) {
        KValue token = dc_array_get(tokens, i);
        token_report_here(token);
        if (token_kind(token) != TOKEN_COMPILER_DIRECTIVE) {
            dc_array_push(out, token);
            continue;
        }
        char module_name[128], connect_alias[128];
        if (parse_connect(token_text(token), module_name, sizeof module_name,
                          connect_alias, sizeof connect_alias) != 0) {
            if (!handle_connect(ctx, source, token_text(token), out, imports)) return false;
            continue;
        }
        ModDirective d;
        int parsed = parse_directive(token_text(token), &d);
        if (parsed == 0) {                 // charget, define...: las ejecuta el parser
            if (!preprocessorCheckDirective(token_text(token))) return false;
            dc_array_push(out, token);
            continue;
        }
        if (parsed < 0) {
            REPORT_ERROR("malformed directive: !#%s\n"
                            "   Usage: !# include \"file.pz\"  or  !# import \"file.pz\" in name\n",
                    token_text(token));
            return false;
        }
        if (d.is_import && !is_identifier(d.alias)) {
            REPORT_ERROR("'%s' is not a valid name; use: !# import \"%s\" in name\n",
                    d.alias, d.path);
            return false;
        }

        const bool people = d.is_import && !is_lib_path(source) && only_for_modules(d.path);
        if (people) g_program.people = true;
        if (people && !ctx->inside_module && !place_is_module()) {
            REPORT_ERROR("\"%s\" is only for modules: put what uses it in one (!# module) and use it with  !# connect \"./file.pz\" in name\n", d.path);
            return false;
        }
        char path[PATH_MAX];
        if (!resolve_path(source, d.path, path)) {
            // Falta un módulo: el programa no puede hacer nada sin él.
            if (d.is_import && is_kintsugi_name(d.path)) {
                report_not_installed(d.path);
                return false;
            }
            // Falta el archivo: aviso y el programa sigue. Con import el
            // nombre queda como objeto vacío (cada campo da null).
            const char* que = d.is_import ? "import" : "include";
            if (is_kintsugi_name(d.path) || is_lib_path(source)) {
                REPORT_WARNING("%s did not find the module \"%s\" of Kintsugi%s; the program "
                                "continues without it\n   A file of yours: !# %s \"./%s.pz\"\n", que, d.path,
                        getenv("KINTSUGI_LIB") ? " (library from KINTSUGI_LIB)" : "", que, d.path);
            } else if (source && d.path[0] != '/') {
                // Las rutas son relativas al archivo, no a la carpeta actual:
                // decir dónde se buscó.
                char dir[PATH_MAX];
                snprintf(dir, sizeof dir, "%s", source);
                REPORT_WARNING("%s did not find %s; the program continues without it\n"
                                "   Looked for %s/%s (paths are relative to %s)\n",
                        que, d.path, dirname(dir), d.path, source);
            } else {
                REPORT_WARNING("%s did not find %s%s%s; the program continues without it\n",
                        que, d.path, source ? " from " : "", source ? source : "");
            }
            if (d.is_import) {
                fprintf(stderr, "   \"%s\" is empty: its fields give null\n", d.alias);
                push_token(out, TOKEN_VAR, NULL);
                push_token(out, TOKEN_IDENTIFIER, d.alias);
                push_token(out, TOKEN_ASSIGN, NULL);
                push_token(out, TOKEN_LEFT_BRACE, NULL);
                push_token(out, TOKEN_RIGHT_BRACE, NULL);
                push_token(out, TOKEN_SEMICOLON, NULL);
            }
            continue;
        }
        // include: cada archivo una vez, así que un ciclo no hace daño.
        if (!d.is_import && dc_dict_has(ctx->included, path)) continue;
        if (is_active(ctx, path)) {
            REPORT_ERROR("circular import: %s imports itself "
                            "(directly or indirectly)\n", path);
            return false;
        }
        bool ok = d.is_import ? import_module(ctx, path, d.path, d.alias, out, imports)
                              : include_file(ctx, path, out, imports);
        if (!ok) return false;
    }
    return true;
}

KValue modules_expand(KValue tokens, const char* source) {
    program_info_clear();
    ModCtx ctx = {
        .included = dc_tree_new(),
        .modules  = dc_tree_new(),
        .active   = dc_array_new(4),
        .connected = dc_tree_new(),
        .next_id  = 0,
    };
    char real[PATH_MAX];
    const char* base = NULL;
    if (source && *source && realpath(source, real)) {
        base = real;
        push_active(&ctx, real);
        dc_dict_put(ctx.included, real, KV_TRUE);
    }
    ctx.main_source = base;
    for (uint32_t i = 0; i < dc_array_len(tokens); i++) {
        if (kind_at(tokens, i) != TOKEN_COMPILER_DIRECTIVE) continue;
        const char *text = token_text(dc_array_get(tokens, i)), *audience = modules_export_audience(text);
        if (directive_rest(text, "module")) ctx.inside_module = 1;
        if (audience && *audience) g_program.people = true;
    }

    tokens = sugar_expand(tokens);   // el programa principal (los demás, en load_tokens)
    KValue out = dc_array_new(dc_array_len(tokens));
    bool ok = true;
    // La shell no tiene archivo: su "fuente" es shell.pz en la carpeta actual.
    char project[PATH_MAX];
    const char* where = base ? base : source;
    if (where && find_project(where, project) && (!base || strcmp(project, base) != 0)) {
        snprintf(g_program.project, sizeof g_program.project, "%s", project);
        ok = apply_project(&ctx, project, out);
    }
    KValue imports = dc_tree_new();
    ok = ok && expand_into(&ctx, tokens, base, out, imports);
    if (ok && dc_tree_size(imports) > 0) {
        KValue rewritten = rewrite_imports(out, &ctx.imported, imports);
        dc_release(out);
        out = rewritten;
        ok = !kv_is_null(out);
    }
    dc_release(imports);
    free(ctx.imported.at);

    if (ok && dc_tree_size(ctx.connected) > 0) {
        KValue rewritten = rewrite_connected(out, ctx.connected);
        dc_release(out);
        out = rewritten;
        ok = !kv_is_null(out);
    }
    token_report_here(KV_NULL);
    dc_release(tokens);
    dc_release(ctx.included);
    dc_release(ctx.modules);
    dc_release(ctx.active);
    dc_release(ctx.connected);
    if (!ok) {
        dc_release(out);
        return KV_NULL;
    }
    return out;
}
