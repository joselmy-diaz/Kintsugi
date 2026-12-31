#include "logging.h"
#include "Preprocessor.h"
#include "Modules.h"
#include "directives.h"
#include "TokenClassifier.h"
#include "compiler.h"
#include "utils/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>
#include <libgen.h>

// Errores con el sitio de la directiva (token_report_here).
#define REPORT_ERROR(...) token_report(KV_NULL, TOKEN_REPORT_ERROR, __VA_ARGS__)
#define REPORT_WARNING(...) token_report(KV_NULL, TOKEN_REPORT_WARNING, __VA_ARGS__)

// Lo que declara el archivo que se compila (y lo que incluye); se vacía en
// preprocessorSetSource. Se compila un programa cada vez, en un solo hilo.
#define MAX_PERMISOS 64
typedef struct { char nombre[48]; char alcance[160]; } PermisoDeclarado;
static struct {
    char source[PATH_MAX];   // el archivo, para las rutas ./ y ../
    bool is_module;          // tiene !# module
    bool is_app;             // tiene !# app
    PermisoDeclarado permissions[MAX_PERMISOS];   // !# permission
    size_t permission_count;
} g_declared;

// ============================================================================
// FUNCIONES AUXILIARES
// ============================================================================

// Eliminar espacios al inicio y final
static char* trim(char* str) {
    if (!str) return NULL;
    
    // Eliminar espacios al inicio
    while (isspace((unsigned char)*str)) str++;
    
    if (*str == 0) return str;
    
    // Eliminar espacios al final
    char* end = str + strlen(str) - 1;
    while (end > str && isspace((unsigned char)*end)) end--;
    end[1] = '\0';
    
    return str;
}

// ============================================================================
// PARSEO DE DIRECTIVAS
// ============================================================================

// ¿La directiva es exactamente esta palabra (seguida de espacio, de comillas o del final)?
static bool palabra_directiva(const char* s, const char* w) {
    size_t n = strlen(w);
    return strncmp(s, w, n) == 0 && (s[n] == '\0' || s[n] == '"' || s[n] == '\'' || isspace((unsigned char)s[n]));
}

// Una directiva que nadie entiende no se puede saltar: un script instalado
// podría correr en el demonio porque su "!# app" está mal escrito.
bool preprocessorCheckDirective(const char* text) {
    text += strspn(text, " \t\r");
    if (!modules_export_audience(text)) {
        REPORT_ERROR("!# %s: who can call it is  for everyone  or  for users\n", text);
        return false;
    }
    KDirectivePlace place = kdirective_place(text, strlen(text));
    if (place == KDIRECTIVE_SCRIPT) return true;
    // include, import y connect (KDIRECTIVE_FILES) ya los separó modules/expand.c.
    if (place == KDIRECTIVE_PROJECT) REPORT_ERROR("!# %s goes in the project.pz of the project, not here", text);
    else REPORT_ERROR("unknown directive: !# %s\n   There are include, import, connect, permission, app, module, "
                      "export, charget and define\n", text);
    return false;
}

static Directive* parseDirective(const char* directive_str) {
    if (!directive_str) return NULL;
    
    Directive* directive = calloc(1, sizeof(Directive));
    directive->command = strdup(directive_str);
    directive->processed = false;
    
    // Crear copia para parsear
    char* str = strdup(directive_str);
    char* trimmed = trim(str);
    
    // Detectar tipo de directiva
    if (palabra_directiva(trimmed, "charget")) {
        directive->type = DIRECTIVE_CHARGET;
        
        // Parsear: charget "file.json" in variable
        char* ptr = trimmed + 7;
        while (isspace(*ptr)) ptr++;
        
        // Extraer archivo
        if (*ptr == '"' || *ptr == '\'') {
            char quote = *ptr++;
            char* file_start = ptr;
            while (*ptr && *ptr != quote) ptr++;
            if (*ptr == quote) {
                directive->file_path = strndup(file_start, ptr - file_start);
                ptr++;
            }
        }
        
        // Buscar "in"
        while (*ptr && strncmp(ptr, "in", 2) != 0) ptr++;
        if (strncmp(ptr, "in", 2) == 0) {
            ptr += 2;
            while (isspace(*ptr)) ptr++;
            directive->variable_name = strdup(trim(ptr));
        }
        
    } else if (palabra_directiva(trimmed, "permission")) {
        directive->type = DIRECTIVE_PERMISO;

        // Parsear: permission NOMBRE "ALCANCE" (el alcance es opcional)
        char* ptr = trimmed + 10;
        while (isspace((unsigned char)*ptr)) ptr++;
        char* name_start = ptr;
        while (*ptr && !isspace((unsigned char)*ptr)) ptr++;
        directive->variable_name = strndup(name_start, ptr - name_start);
        while (isspace((unsigned char)*ptr)) ptr++;
        if (*ptr == '"' || *ptr == '\'') {
            char quote = *ptr++;
            char* start = ptr;
            while (*ptr && *ptr != quote) ptr++;
            directive->value = strndup(start, ptr - start);
        } else {
            directive->value = strdup(trim(ptr));
        }

    } else if (palabra_directiva(trimmed, "app")) {
        // !# app: instalada, el demonio no la arranca; se abre con
        // `kintsugictl run NOMBRE` en la sesión de quien la usa.
        directive->type = DIRECTIVE_MODULE;
        g_declared.is_app = true;

    } else if (palabra_directiva(trimmed, "module") || palabra_directiva(trimmed, "export")) {
        // El demonio las lee del .pz al cargar el script (kit/vm/src/directives.c).
        // `!# module` va solo: con algo detrás se avisa (no se ignora).
        directive->type = DIRECTIVE_MODULE;
        if (palabra_directiva(trimmed, "module")) {
            char* resto = trimmed + 6;
            while (*resto && isspace((unsigned char)*resto)) resto++;
            if (*resto && strncmp(resto, "//", 2) != 0) directive->value = strdup(resto);
            else g_declared.is_module = true;
        }

    } else if (palabra_directiva(trimmed, "define")) {
        directive->type = DIRECTIVE_DEFINE;
        
        // Parsear: define NAME value
        char* ptr = trimmed + 6;
        while (isspace(*ptr)) ptr++;
        char* name_start = ptr;
        while (*ptr && !isspace(*ptr)) ptr++;
        directive->variable_name = strndup(name_start, ptr - name_start);
        
        while (isspace(*ptr)) ptr++;
        directive->value = strdup(ptr);
        
    } else {
        directive->type = DIRECTIVE_UNKNOWN;
    }
    
    free(str);
    return directive;
}

bool preprocessorIsModule(void) { return g_declared.is_module; }
bool preprocessorIsApp(void) { return g_declared.is_app; }

size_t preprocessorPermisoCount(void) { return g_declared.permission_count; }

const char* preprocessorPermiso(size_t i, const char** alcance) {
    if (i >= g_declared.permission_count) return NULL;
    if (alcance) *alcance = g_declared.permissions[i].alcance;
    return g_declared.permissions[i].nombre;
}

static bool executePermiso(Directive* directive) {
    const char* nombre = directive->variable_name;
    const char* alcance = directive->value ? directive->value : "";
    if (!nombre || !*nombre) {
        REPORT_ERROR("!# permission needs a name: !# permission state.read \"key.*\"");
        return false;
    }
    if (strlen(nombre) >= sizeof g_declared.permissions[0].nombre || strlen(alcance) >= sizeof g_declared.permissions[0].alcance) {
        REPORT_ERROR("!# permission too long: %s", directive->command);
        return false;
    }
    for (size_t i = 0; i < g_declared.permission_count; i++) {
        if (strcmp(g_declared.permissions[i].nombre, nombre) == 0 && strcmp(g_declared.permissions[i].alcance, alcance) == 0)
            return true;   // repetido
    }
    if (g_declared.permission_count >= MAX_PERMISOS) {
        REPORT_ERROR("Too many !# permission (at most %d)", MAX_PERMISOS);
        return false;
    }
    snprintf(g_declared.permissions[g_declared.permission_count].nombre, sizeof g_declared.permissions[0].nombre, "%s", nombre);
    snprintf(g_declared.permissions[g_declared.permission_count].alcance, sizeof g_declared.permissions[0].alcance, "%s", alcance);
    g_declared.permission_count++;
    return true;
}

void preprocessorSetSource(const char* source_file) {
    g_declared.permission_count = 0;
    g_declared.is_module = g_declared.is_app = false;
    snprintf(g_declared.source, sizeof g_declared.source, "%s", source_file ? source_file : "");
}

// ============================================================================
// RESOLUCIÓN DE RUTAS
// ============================================================================

// Resuelve la ruta de un archivo de directiva relativa al archivo fuente.
// - Si directive_path es absoluta, se usa tal cual.
// - Si empieza por ./ o ../ y se conoce el archivo fuente, se resuelve respecto a él.
// - Si falla realpath, se devuelve la ruta combinada sin normalizar.
static char* resolveDirectivePath(const char* directive_path) {
    if (!directive_path || *directive_path == '\0') return NULL;
    
    // Ruta absoluta: devolver copia directa
    if (directive_path[0] == '/') {
        return strdup(directive_path);
    }

    // Rutas que empiezan con "./" o "../" se resuelven
    // respecto al archivo fuente; el resto se deja relativo al CWD
    bool is_explicit_relative =
        (strncmp(directive_path, "./", 2) == 0) ||
        (strncmp(directive_path, "../", 3) == 0);

    if (!is_explicit_relative) {
        // Mantener el comportamiento clásico: relativo al directorio actual
        char* resolved = realpath(directive_path, NULL);
        if (resolved) return resolved;
        return strdup(directive_path);
    }

    const char* source_file = g_declared.source;

    // Si no conocemos el archivo fuente, usar ruta tal cual
    if (!source_file || *source_file == '\0') {
        char* direct = strdup(directive_path);
        return direct;
    }

    char source_copy[PATH_MAX];
    strncpy(source_copy, source_file, PATH_MAX - 1);
    source_copy[PATH_MAX - 1] = '\0';

    char* dir = dirname(source_copy); // dirname modifica el buffer local

    char combined[PATH_MAX];
    if (snprintf(combined, sizeof(combined), "%s/%s", dir, directive_path) >= (int)sizeof(combined)) {
        // Ruta combinada demasiado larga
        return NULL;
    }

    // Intentar normalizar con realpath
    char* resolved = realpath(combined, NULL);
    if (resolved) {
        return resolved; // malloc'd por realpath
    }

    // Si realpath falla, devolver copia de la ruta combinada
    return strdup(combined);
}

// ============================================================================
// EJECUCIÓN DE DIRECTIVAS
// ============================================================================

static bool executeCharget(Directive* directive, Compiler* compiler) {
    if (!directive->file_path || !directive->variable_name) {
        REPORT_ERROR("charget needs a file and a variable");
        return false;
    }

    // "./x" y "../x" son relativas al script; el resto, al directorio actual.
    char* resolved = resolveDirectivePath(directive->file_path);
    if (resolved) {
        free(directive->file_path);
        directive->file_path = resolved;
    }

    modules_note_source(directive->file_path);
    KValue buffer = dc_buffer_new(4096);
    if (!dc_buffer_read_file(buffer, directive->file_path)) {
        REPORT_ERROR("charget could not read %s", directive->file_path);
        dc_release(buffer);
        return false;
    }
    DcBuffer* file = dc_buffer_ptr(buffer);
    const char* text = (const char*)file->buffer;
    size_t length = file->head;
    if (length >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) {   // la marca que dejan algunos editores
        text += 3;
        length -= 3;
    }
    KValue json_obj;
    char problem[128];
    unsigned line;
    bool read = json_parse_line(text, length, &json_obj, problem, sizeof problem, &line);
    dc_release(buffer);
    if (!read) {
        REPORT_ERROR("charget: the JSON of %s is not valid: line %u: %s", directive->file_path, line, problem);
        return false;
    }
    LOG_INFO("📦 Loading JSON: %s -> %s", directive->file_path, directive->variable_name);
    compiler_define_global(compiler, directive->variable_name, json_obj);
    dc_release(json_obj);
    return true;
}

static bool executeDefine(Directive* directive, Compiler* compiler) {
    if (!directive->variable_name || !directive->value) {
        REPORT_ERROR("define needs a name and a value");
        return false;
    }
    
    LOG_INFO("🔧 Defining: %s = %s", directive->variable_name, directive->value);
    
    // La constante se emite como una variable con su valor (igual que charget).
    KValue value_obj = dc_string_new(directive->value);
    compiler_define_global(compiler, directive->variable_name, value_obj);
    dc_release(value_obj);
    
    LOG_INFO("✅ Constant '%s' defined", directive->variable_name);
    return true;
}

static bool executeDirective(Directive* directive, Compiler* compiler) {
    if (!directive || directive->processed) return false;
    
    bool success = false;
    
    switch (directive->type) {
        case DIRECTIVE_CHARGET:
            success = executeCharget(directive, compiler);
            break;
            
        case DIRECTIVE_DEFINE:
            success = executeDefine(directive, compiler);
            break;

        case DIRECTIVE_PERMISO:
            success = executePermiso(directive);
            break;

        case DIRECTIVE_MODULE:
            if (directive->value) {
                REPORT_WARNING("%s: \"!# module\" takes nothing after it; it marks this script as a daemon module.",
                               directive->command);
                fprintf(stderr, "   To use a module: !# connect \"NAME\" in NAME  (or !# connect \"./file.pz\" in NAME)\n");
                success = false;
            } else {
                success = true;
            }
            break;
            
        case DIRECTIVE_UNKNOWN:   // ya la rechazó preprocessorCheckDirective
            success = false;
            break;
    }
    
    directive->processed = success;
    return success;
}

// ============================================================================
// PROCESAMIENTO DE TOKENS (IN-PLACE)
// ============================================================================

static void freeDirective(Directive* directive);

void preprocessDirectives(KValue token, Compiler* compiler) {
    // Procesar directiva (el token no pasa al stream del parser). Los errores
    // de dentro llevan el sitio de la directiva.
    const char* directive_text = token_text(token);
    token_report_here(token);
    Directive* directive = parseDirective(directive_text);
    if (directive) {
        if (!executeDirective(directive, compiler))
            REPORT_ERROR("could not process the directive: !#%s", directive_text);
        freeDirective(directive);
    }
}

// ============================================================================
// LIBERACIÓN DE MEMORIA
// ============================================================================

static void freeDirective(Directive* directive) {
    if (!directive) return;
    
    free(directive->command);
    free(directive->file_path);
    free(directive->variable_name);
    free(directive->value);
    free(directive);
}
