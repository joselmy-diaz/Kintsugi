// Las funciones que da un plugin, leídas de la tabla de símbolos dinámicos de
// su archivo (plugin_symbols.h).
#include "plugin_symbols.h"

#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "logging.h"

static const char PREFIX[] = "kfn_";
#define PREFIX_LENGTH (sizeof PREFIX - 1)

char* plugin_library_name(const char* path) {
    const char* slash = strrchr(path, '/');
    const char* name = slash ? slash + 1 : path;
    if (strncmp(name, "lib", 3) == 0) name += 3;
    const char* extension = strstr(name, ".so");
    return strndup(name, extension ? (size_t)(extension - name) : strlen(name));
}

// ---------------------------------------------------------------- el archivo

typedef struct {
    char*  names;   // la tabla de textos, acabada en '\0'
    size_t names_size;
    Elf64_Sym* symbols;
    size_t count;
} Table;

static void* read_section(FILE* f, const Elf64_Shdr* section) {
    char* data = malloc(section->sh_size + 1);
    if (data && (fseek(f, (long)section->sh_offset, SEEK_SET) != 0 ||
                 fread(data, 1, section->sh_size, f) != section->sh_size)) {
        free(data);
        return NULL;
    }
    if (data) data[section->sh_size] = '\0';
    return data;
}

static bool read_table(FILE* f, Table* table) {
    Elf64_Ehdr header;
    if (fread(&header, sizeof header, 1, f) != 1 || memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
        header.e_ident[EI_CLASS] != ELFCLASS64) return false;
    Elf64_Shdr* sections = malloc((size_t)header.e_shnum * sizeof *sections);
    bool ok = sections && fseek(f, (long)header.e_shoff, SEEK_SET) == 0 &&
              fread(sections, sizeof *sections, header.e_shnum, f) == header.e_shnum;
    for (int i = 0; ok && i < header.e_shnum; i++) {
        if (sections[i].sh_type != SHT_DYNSYM || sections[i].sh_link >= header.e_shnum) continue;
        const Elf64_Shdr* names = &sections[sections[i].sh_link];
        table->names = read_section(f, names);
        table->names_size = names->sh_size;
        table->symbols = read_section(f, &sections[i]);
        table->count = sections[i].sh_size / sizeof *table->symbols;
        ok = table->names && table->symbols;
        break;
    }
    free(sections);
    return ok;
}

// El nombre del símbolo i si es una función kfn_ que exporta el archivo, o NULL.
static const char* function_name(const Table* table, size_t i) {
    const Elf64_Sym* s = &table->symbols[i];
    unsigned char bind = ELF64_ST_BIND(s->st_info);
    if (ELF64_ST_TYPE(s->st_info) != STT_FUNC || s->st_shndx == SHN_UNDEF ||
        (bind != STB_GLOBAL && bind != STB_WEAK) || s->st_name >= table->names_size) return NULL;
    const char* name = table->names + s->st_name;
    if (strncmp(name, PREFIX, PREFIX_LENGTH) != 0 || !name[PREFIX_LENGTH]) return NULL;
    return strncmp(name, "kfn_plugin_", 11) == 0 ? NULL : name;
}

// ---------------------------------------------------------------- las funciones

// ¿Es la firma o la descripción de otra? kfn_x_args lo es si existe kfn_x; si
// no, es la función "args" del módulo x (kfn_main_args: args()).
static bool is_helper(const Table* table, const char* name) {
    size_t length = strlen(name);
    if (length <= 5 || (strcmp(name + length - 5, "_args") != 0 && strcmp(name + length - 5, "_desc") != 0)) return false;
    for (size_t i = 0; i < table->count; i++) {
        const char* other = function_name(table, i);
        if (other && strlen(other) == length - 5 && strncmp(other, name, length - 5) == 0) return true;
    }
    return false;
}

static bool add_symbol(PluginSymbols* out, const char* name, const char* library) {
    PluginSymbol* longer = realloc(out->list, (out->count + 1) * sizeof *longer);
    if (!longer) return false;
    out->list = longer;
    PluginSymbol* s = &out->list[out->count];
    s->symbol = strdup(name);
    if (!s->symbol) return false;
    const char* rest = s->symbol + PREFIX_LENGTH;
    const char* line = strchr(rest, '_');
    bool has_module = line && line > rest;
    s->module = has_module ? strndup(rest, (size_t)(line - rest)) : strdup(library);
    s->function = line ? line + 1 : rest;
    out->count++;
    return s->module != NULL;
}

bool plugin_symbols_read(const char* path, PluginSymbols* out) {
    *out = (PluginSymbols){ 0 };
    FILE* f = fopen(path, "rb");
    Table table = { 0 };
    char* library = plugin_library_name(path);
    bool ok = f && library && read_table(f, &table);
    if (!ok) LOG_ERROR("%s is not a library that can be read", path);
    for (size_t i = 0; ok && i < table.count; i++) {
        const char* name = function_name(&table, i);
        if (name && !is_helper(&table, name)) ok = add_symbol(out, name, library);
    }
    if (f) fclose(f);
    free(table.names);
    free(table.symbols);
    free(library);
    return ok;
}

void plugin_symbols_free(PluginSymbols* symbols) {
    for (size_t i = 0; i < symbols->count; i++) {
        free(symbols->list[i].symbol);
        free(symbols->list[i].module);
    }
    free(symbols->list);
    *symbols = (PluginSymbols){ 0 };
}

bool plugin_symbols_give(const PluginSymbols* symbols, const char* module) {
    for (size_t i = 0; i < symbols->count; i++)
        if (strcmp(symbols->list[i].module, module) == 0) return true;
    return false;
}
