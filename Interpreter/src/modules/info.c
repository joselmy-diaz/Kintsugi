// Lo que se sabe del último programa expandido (ProgramInfo) y las preguntas de
// Modules.h que lo leen. Se compila un programa cada vez, en un solo hilo.
#include "internal.h"
#include <stdlib.h>
#include <string.h>

ProgramInfo g_program;
// Lo fija quien compila y vale para los programas siguientes.
static bool g_shell;

void modules_set_shell(bool shell) { g_shell = shell; }
bool modules_is_shell(void) { return g_shell; }

void program_info_clear(void) {
    ProgramInfo* p = &g_program;
    for (size_t i = 0; i < p->source_count; i++) free(p->sources[i]);
    free(p->sources);
    p->sources = NULL;
    p->source_count = p->source_cap = 0;
    p->connect_count = p->used_count = p->app_file_count = 0;
    p->people = false;
    p->project[0] = p->app_name[0] = p->app_icon[0] = p->dev_mode[0] = '\0';
}

static const char* or_null(const char* text) { return text[0] ? text : NULL; }

const char* modules_project_file(void) { return or_null(g_program.project); }
const char* modules_app_name(void) { return or_null(g_program.app_name); }
const char* modules_app_icon(void) { return or_null(g_program.app_icon); }
const char* modules_dev_mode(void) { return or_null(g_program.dev_mode); }
bool modules_has_people(void) { return g_program.people; }

size_t modules_app_file_count(void) { return g_program.app_file_count; }
const char* modules_app_file(size_t i) { return i < g_program.app_file_count ? g_program.app_files[i] : NULL; }

size_t modules_connect_count(void) { return g_program.connect_count; }
const char* modules_connect_module(size_t i) { return i < g_program.connect_count ? g_program.connects[i].module : NULL; }
const char* modules_connect_path(size_t i) { return i < g_program.connect_count ? g_program.connects[i].path : NULL; }

size_t modules_source_count(void) { return g_program.source_count; }
const char* modules_source(size_t i) { return i < g_program.source_count ? g_program.sources[i] : NULL; }

void modules_note_source(const char* path) {
    ProgramInfo* p = &g_program;
    for (size_t i = 0; i < p->source_count; i++)
        if (strcmp(p->sources[i], path) == 0) return;
    if (p->source_count == p->source_cap) {
        size_t cap = p->source_cap ? p->source_cap * 2 : 16;
        char** grown = realloc(p->sources, cap * sizeof *grown);
        if (!grown) return;
        p->sources = grown;
        p->source_cap = cap;
    }
    char* copy = strdup(path);
    if (copy) p->sources[p->source_count++] = copy;
}
