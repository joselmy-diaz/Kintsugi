// project.pz: lo que vale para todos los scripts de un proyecto.
#include "internal.h"
#include "logging.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// ============================================================================
// project.pz: directivas comunes a todos los .pz de un proyecto
// ============================================================================
//
// Se busca en la carpeta del programa y en las de arriba, hasta la raíz del
// repositorio git (la carpeta con .git) o la carpeta personal, sin pasar de
// ellas. Solo admite !# connect y !# permission (sus módulos y permisos valen
// para todos los scripts del proyecto), !# name y !# icon (cómo sale la app
// en el menú de aplicaciones al instalarla), !# files (lo que se copia con
// ella) y !# dev (qué hacer si lo instalado ya no es lo de la carpeta).

static bool path_exists(const char* path, bool dir) {
    struct stat st;
    return stat(path, &st) == 0 && (dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
}

bool find_project(const char* source, char out[PATH_MAX]) {
    if (!source) return false;
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", source);
    char* slash = strrchr(dir, '/');
    if (!slash) return false;
    *slash = '\0';
    const char* home = getenv("HOME");
    for (int depth = 0; depth < 32; depth++) {
        char candidate[PATH_MAX + 16];
        snprintf(candidate, sizeof candidate, "%s/project.pz", dir);
        if (path_exists(candidate, false) && realpath(candidate, out)) return true;
        char git[PATH_MAX + 8];
        snprintf(git, sizeof git, "%s/.git", dir);
        if (path_exists(git, true) || path_exists(git, false)) return false;
        if (home && strcmp(dir, home) == 0) return false;
        slash = strrchr(dir, '/');
        if (!slash || slash == dir) return false;
        *slash = '\0';
    }
    return false;
}

// "./assets", "./themes" (varias !# files se suman).
static bool app_files_directive(const char* p) {
    do {
        if (g_program.app_file_count >= MAX_APP_FILES) {
            REPORT_ERROR("!# files: too many paths (at most %d); give their folder\n", MAX_APP_FILES);
            return false;
        }
        p = quoted_text(p, g_program.app_files[g_program.app_file_count], sizeof g_program.app_files[0]);
        if (p) g_program.app_file_count++;
    } while (p && *p == ',' && p++);
    if (directive_end(p)) return true;
    REPORT_ERROR("!# files needs paths in quotes: !# files \"./assets\", \"./themes\"\n");
    return false;
}

// !# dev "ask" | "reinstall" | "warn"; sin nada detrás, "ask".
static bool dev_directive(const char* p) {
    char mode[sizeof g_program.dev_mode] = "ask";
    while (isspace((unsigned char)*p)) p++;
    const char* end = directive_end(p) ? p : quoted_text(p, mode, sizeof mode);
    if (!directive_end(end) || (strcmp(mode, "ask") && strcmp(mode, "reinstall") && strcmp(mode, "warn"))) {
        REPORT_ERROR("!# dev is \"ask\", \"reinstall\" or \"warn\": !# dev \"ask\"\n");
        return false;
    }
    snprintf(g_program.dev_mode, sizeof g_program.dev_mode, "%s", mode);
    return true;
}

// !# name "...", !# icon "...", !# files "..." y !# dev "...": no son del programa, se guardan para quien lo
// instala (ctl.compile). *mine: la directiva es una de ellas.
static bool app_directive(const char* text, const char* project, bool* mine) {
    bool icon = directive_is(text, "icon");
    bool files = directive_is(text, "files");
    bool dev = directive_is(text, "dev");
    *mine = icon || files || dev || directive_is(text, "name");
    if (!*mine) return true;
    while (isspace((unsigned char)*text)) text++;
    if (files) return app_files_directive(text + 5);
    if (dev) return dev_directive(text + 3);
    char value[PATH_MAX];
    if (!directive_end(quoted_text(text + 4, value, icon ? sizeof value : sizeof g_program.app_name))) {   // "icon" y "name" miden 4
        if (icon) REPORT_ERROR("!# icon needs the path of an image: !# icon \"./assets/logo.svg\"\n");
        else REPORT_ERROR("!# name needs a short text: !# name \"My app\"\n");
        return false;
    }
    if (!icon) {
        snprintf(g_program.app_name, sizeof g_program.app_name, "%s", value);
        return true;
    }
    // Relativa a project.pz. Que exista lo mira quien instala: para ejecutar
    // el programa no hace falta.
    const char* slash = strrchr(project, '/');
    int n = value[0] == '/' || !slash
        ? snprintf(g_program.app_icon, sizeof g_program.app_icon, "%s", value)
        : snprintf(g_program.app_icon, sizeof g_program.app_icon, "%.*s/%s", (int)(slash - project), project, value);
    if (n < 0 || (size_t)n >= sizeof g_program.app_icon) {
        g_program.app_icon[0] = '\0';
        REPORT_ERROR("!# icon: the path is too long\n");
        return false;
    }
    return true;
}

bool apply_project(ModCtx* ctx, const char* project, KValue out) {
    KValue tokens = load_tokens(project);
    if (kv_is_null(tokens)) {
        REPORT_WARNING("could not read %s; the program continues without it\n", project);
        return true;
    }
    bool ok = true;
    KValue kept = dc_array_new(dc_array_len(tokens));   // lo que es del programa
    for (uint32_t i = 0; ok && i < dc_array_len(tokens); i++) {
        KValue token = dc_array_get(tokens, i);
        token_report_here(token);
        const char* text = token_kind(token) == TOKEN_COMPILER_DIRECTIVE ? token_text(token) : NULL;
        bool mine = false;
        if (text) ok = app_directive(text, project, &mine);
        if (mine) continue;
        dc_array_push(kept, token);
        if (!text || !(directive_is(text, "connect") || directive_is(text, "permission"))) {
            if (text) REPORT_ERROR("%s can only hold  !# connect,  !# permission,  !# name,  !# icon,  !# files  and  !# dev  "
                                   "(found !#%s)\n", project, text);
            else REPORT_ERROR("%s can only hold  !# connect,  !# permission,  !# name,  !# icon,  !# files  and  !# dev;  "
                                 "put the code in another .pz of the project\n", project);
            ok = false;
        }
    }
    if (ok) {
        LOG_INFO("📁 project: %s (its !# connect and !# permission apply to this program)", project);
        KValue none = dc_tree_new();
        ok = expand_into(ctx, kept, project, out, none);
        dc_release(none);
    }
    dc_release(kept);
    dc_release(tokens);
    return ok;
}
