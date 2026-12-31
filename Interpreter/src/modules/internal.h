#ifndef MODULES_INTERNAL_H
#define MODULES_INTERNAL_H

// Lo que comparten los archivos de esta carpeta (Modules.h es lo que usan los demás).
// Cada archivo que se importa se expande igual que el programa, así que expand.c,
// import.c y connect.c se llaman entre sí.

#include "Modules.h"
#include "TokenClassifier.h"
#include "piece.h"
#include "plugin_info.h"
#include <limits.h>
#include <stdbool.h>

// Errores con el sitio del token por el que se va (token_report_here).
#define REPORT_ERROR(...) token_report(KV_NULL, TOKEN_REPORT_ERROR, __VA_ARGS__)
#define REPORT_WARNING(...) token_report(KV_NULL, TOKEN_REPORT_WARNING, __VA_ARGS__)

// Trozos [from, to) de los tokens de un archivo que vienen de otros que importa: ya
// están resueltos, y sus nombres son suyos (rewrite_imports no los mira).
typedef struct { uint32_t (*at)[2]; size_t count, cap; } Ranges;

typedef struct {
    KValue included;   // árbol: ruta -> true (cada archivo se incluye una vez)
    KValue modules;    // árbol: ruta -> datos del archivo importado (ver import_module)
    KValue active;     // rutas que se están expandiendo (para ver ciclos)
    KValue connected;  // árbol: nombre -> módulo del demonio (!# connect)
    const char* main_source;   // ruta real del programa (o NULL)
    bool own_module;           // se importa un módulo de este equipo (!# connect, ver is_own_module)
    int    inside_module;      // > 0: se expande uno de ellos, o el programa es un módulo
    Ranges imported;           // lo que ya está en `out` de los archivos importados
    int    next_id;
} ModCtx;

typedef struct {
    bool is_import;
    char path[PATH_MAX];
    char alias[128];
} ModDirective;

#define LIB_PREFIX "kintsugi:"
#define LIB_PREFIX_LENGTH (sizeof LIB_PREFIX - 1)

typedef struct {
    const char* name;       // como se escribe en el código
    const char* imported;   // el nombre que se importa para tenerlo
    bool        required;   // false: se puede importar, pero no hace falta
} PluginModule;

// ==================== info.c ====================

#define MAX_CONNECTS 32
#define MAX_APP_FILES 64
#define MAX_USED_PLUGINS 64

typedef struct {
    char module[128];
    char path[PATH_MAX];   // "" si se conectó por nombre
} Connect;

/**
 * Lo que se sabe del último programa expandido, para quien pregunta después de
 * compilar (los modules_* de Modules.h). Es de info.c, que lo vacía al empezar otro
 * (program_info_clear); lo rellena el archivo que se dice en cada campo.
 */
typedef struct {
    char**  sources;            // los archivos leídos: modules_note_source
    size_t  source_count, source_cap;
    Connect connects[MAX_CONNECTS];                // connect.c
    size_t  connect_count;
    const PluginInfo* used[MAX_USED_PLUGINS];      // plugins.c: los plugins que importa
    size_t  used_count;
    bool    people;             // expand.c: dice quién lo llama, o usa accounts
    char    project[PATH_MAX];  // expand.c: el project.pz aplicado, o ""
    // project.c: !# name, !# icon, !# files y !# dev de ese project.pz ("" si no lo dice)
    char    app_name[128];
    char    app_icon[PATH_MAX];
    char    app_files[MAX_APP_FILES][256];
    size_t  app_file_count;
    char    dev_mode[16];
} ProgramInfo;
extern ProgramInfo g_program;
void program_info_clear(void);

// ==================== tokens.c ====================

int kind_at(KValue tokens, uint32_t i);
void push_token(KValue out, int kind, const char* text);
bool is_identifier(const char* s);
const char* identifier_at(KValue tokens, uint32_t i);
bool is_assign(int kind);
uint32_t chain_end(KValue tokens, uint32_t i);
uint32_t matching(KValue tokens, uint32_t open, int open_kind, int close_kind);
bool is_object_key(KValue tokens, uint32_t i);
void emit_alias(KValue out, const char* alias, const char* object);

// ==================== directives.c ====================

const char* directive_rest(const char* text, const char* word);
int parse_directive(const char* text, ModDirective* d);
int parse_connect(const char* text, char* module, size_t module_size, char* alias, size_t alias_size);
bool is_own_permission(const char* text);
bool directive_is(const char* text, const char* word);
const char* quoted_text(const char* p, char* out, size_t size);
bool directive_end(const char* p);

// ==================== files.c ====================

bool is_lib_path(const char* path);
bool is_kintsugi_name(const char* path);
bool lib_has(const char* name);
bool place_is_module(void);
bool only_for_modules(const char* name);
bool resolve_path(const char* source, const char* rel, char out[PATH_MAX]);
KValue scan_text(KValue buffer, const char* path);
KValue load_tokens(const char* path);

// ==================== names.c ====================

void collect_names(KValue tokens, KValue names, KValue order);
void hidden_name(char* out, size_t size, int id, const char* name);
void rename_module(KValue tokens, KValue names, int id);

// ==================== import.c ====================

KValue rewrite_imports(KValue tokens, const Ranges* done, KValue imports);
bool import_module(ModCtx* ctx, const char* path, const char* written, const char* alias, KValue out, KValue imports);

// ==================== connect.c ====================

bool handle_connect(ModCtx* ctx, const char* source, const char* text, KValue out, KValue imports);
bool check_wait(KValue tokens, uint32_t at, const char* alias, const char* member);
KValue rewrite_connected(KValue tokens, KValue connected);

// ==================== plugins.c ====================

KValue plugin_pass(KValue tokens, const char* source);
void report_not_installed(const char* name);

// ==================== project.c ====================

bool find_project(const char* source, char out[PATH_MAX]);
bool apply_project(ModCtx* ctx, const char* project, KValue out);

// ==================== expand.c ====================

// imports: los archivos importados con su nombre en el archivo que se expande
// (alias -> datos); include comparte los del archivo que lo incluye.
void push_active(ModCtx* ctx, const char* path);
void pop_active(ModCtx* ctx);
bool expand_into(ModCtx* ctx, KValue tokens, const char* source, KValue out, KValue imports);

#endif
