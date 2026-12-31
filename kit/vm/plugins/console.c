
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "utils/string_utils.h"
#include "utils/num_cast.h"
#include "vm_output.h"
#include "VMInstruction.h"

// ============================================================================
// SALIDA
// ============================================================================
// Todo lo que imprimen estas funciones pasa por vm_write: en el cliente va a
// stdout como siempre; en el demonio queda en el registro de cada script.
// KFN_FUN se redefine para abrir la salida antes de cada función y
// entregarla al final, y printf/dc_printf escriben en ella.

static _Thread_local FILE* console_out = NULL;

#undef KFN_FUN
#define KFN_FUN(name) \
    static KValue console_impl_##name(KContext* ctx, KValue args, KValue self); \
    KFN_EXPORT KValue kfn_##name(KContext* ctx, KValue args, KValue self) { \
        VmOut out; \
        vm_out_begin(&out); \
        FILE* previous = console_out; \
        console_out = out.file; \
        KValue result = console_impl_##name(ctx, args, self); \
        console_out = previous; \
        vm_out_end(&out, kctx_vm(ctx)); \
        return result; \
    } \
    static KValue console_impl_##name(KContext* ctx, KValue args, KValue self)

#define printf(...) fprintf(console_out ? console_out : stdout, __VA_ARGS__)
#define dc_printf(v) dc_fprint(console_out ? console_out : stdout, (v))
#define fflush(f) fflush(console_out ? console_out : (f))

// ============================================================================
// METADATOS DEL PLUGIN
// ============================================================================

KFN_PLUGIN_NAME("console");
KFN_PLUGIN_VERSION("0.1.0");
KFN_PLUGIN_DESC("Console plugin with advanced printing functions");

// ============================================================================
// CÓDIGOS ANSI PARA COLORES
// ============================================================================

// Con colores solo si la salida es una terminal y no hay NO_COLOR
// (https://no-color.org). En el demonio la salida va al registro: sin colores.
static const char* ansi(const char* code) {
    const char* no_color = getenv("NO_COLOR");
    if ((no_color && *no_color) || !isatty(STDOUT_FILENO)) return "";
    return code;
}

#define ANSI_RESET   ansi("\x1b[0m")
#define ANSI_BOLD    ansi("\x1b[1m")
#define ANSI_DIM     ansi("\x1b[2m")

#define ANSI_RED     ansi("\x1b[31m")
#define ANSI_GREEN   ansi("\x1b[32m")
#define ANSI_YELLOW  ansi("\x1b[33m")
#define ANSI_BLUE    ansi("\x1b[34m")
#define ANSI_MAGENTA ansi("\x1b[35m")
#define ANSI_CYAN    ansi("\x1b[36m")
#define ANSI_WHITE   ansi("\x1b[37m")

// ============================================================================
// Imprimir valores (común a log, color, error, warn...)
// ============================================================================

static void print_container(KValue v, int depth);

// ¿Hay una función con capturas dentro? dc_printf la mostraría como el objeto
// que es por dentro, con los valores que captura.
#define PRINT_DEPTH 32   // como dc_print

static bool holds_closure(KValue v, int depth);
static bool entry_holds_closure(const char* key, KValue value, void* ud) {
    (void)key;
    int* depth = ud;   // -1: encontrada
    if (!holds_closure(value, *depth + 1)) return true;
    *depth = -1;
    return false;
}

static bool holds_closure(KValue v, int depth) {
    if (depth > PRINT_DEPTH) return false;
    if (kv_type(v) == TYPE_ARRAY) {
        uint32_t n = dc_array_len(v);
        for (uint32_t i = 0; i < n; i++)
            if (holds_closure(dc_array_get(v, i), depth + 1)) return true;
        return false;
    }
    if (!dc_is_dict(v)) return false;
    if (vm_is_closure(v)) return true;
    int state = depth;
    dc_dict_foreach(v, entry_holds_closure, &state);
    return state < 0;
}

static void print_item(KValue v, int depth) {
    if (vm_is_closure(v)) printf("%s<function>%s", ANSI_GREEN, ANSI_RESET);
    else if (depth <= PRINT_DEPTH && holds_closure(v, depth)) print_container(v, depth);
    else dc_printf(v);
}

typedef struct { int depth; bool first; } PrintFields;
static bool print_field(const char* key, KValue value, void* ud) {
    PrintFields* fields = ud;
    printf("%s%s: ", fields->first ? "" : ", ", key);
    fields->first = false;
    print_item(value, fields->depth + 1);
    return true;
}

// Un arreglo u objeto con alguna función dentro, como lo escribe dc_print.
static void print_container(KValue v, int depth) {
    if (dc_is_dict(v)) {
        PrintFields fields = { depth, true };
        printf("{");
        dc_dict_foreach(v, print_field, &fields);
        printf("}");
        return;
    }
    uint32_t n = dc_array_len(v);
    printf("[");
    for (uint32_t i = 0; i < n; i++) {
        if (i) printf(", ");
        print_item(dc_array_get(v, i), depth + 1);
    }
    printf("]");
}

// Imprime los valores separados por espacios: las cadenas tal cual, los
// números como al concatenarlos (los enteros, exactos: no pasan por double) y
// lo demás con dc_printf.
// Los null no se imprimen.
static void print_values(KValue rest) {
    if (!dc_is_array(rest)) return;
    uint32_t count = dc_array_len(rest);
    for (uint32_t i = 0; i < count; i++) {
        KValue item = dc_array_get(rest, i);
        if (kv_is_null(item)) continue;
        if (dc_is_string(item)) {
            fwrite(dc_string_chars(item), 1, dc_string_len(item), console_out ? console_out : stdout);
        } else if (kv_is_number(item)) {
            char num[KV_NUMBER_TEXT_MAX];
            vm_concat_text(item, num, sizeof num);
            printf("%s", num);
        } else {
            print_item(item, 0);   // sin salto de línea: el salto va al final
        }
        if (i + 1 < count) printf(" ");
    }
}

// Cuerpo de las funciones de un solo argumento "...args": prefijo (color y
// etiqueta), los valores y el reset de color.
static KValue print_line(Args* a, KValue args, const char* color, const char* label) {
    argsParse(a, args);
    printf("%s%s", color, label);
    print_values(argRest(a));
    printf("%s\n", ANSI_RESET);
    argsFree(a);
    return KV_NULL;
}

static Args* rest_args(void) {
    Args* a = argsNew(1);
    argAdd(a, "args", ARG_REST, KV_NULL);
    return a;
}

// console.log, error, warn, success, info y debug solo cambian el prefijo.
#define CONSOLE_PRINT(name, desc, color, label)                              \
    KFN_ARGS(name) { return rest_args(); }                                   \
    KFN_DESC(name) { return desc; }                                          \
    KFN_FUN(name) {                                                          \
        (void)ctx; (void)self;                                               \
        return print_line(rest_args(), args, color, label);                  \
    }

CONSOLE_PRINT(console_log, "Prints values to the console separated by spaces", "", "")
CONSOLE_PRINT(console_error, "Prints an error message in red with the ❌ prefix", ANSI_RED, "❌ ERROR: ")
CONSOLE_PRINT(console_warn, "Prints a warning in yellow with the ⚠️ prefix", ANSI_YELLOW, "⚠️  WARN: ")
CONSOLE_PRINT(console_success, "Prints a success message in green with the ✅ prefix", ANSI_GREEN, "✅ SUCCESS: ")
CONSOLE_PRINT(console_info, "Prints an info message in cyan with the ℹ️ prefix", ANSI_CYAN, "ℹ️  INFO: ")
CONSOLE_PRINT(console_debug, "Prints a debug message in magenta with the 🐛 prefix", ANSI_MAGENTA, "🐛 DEBUG: ")

// ============================================================================
// console.color(color, ...args)
// ============================================================================

KFN_ARGS(console_color) {
    Args* a = argsNew(2);
    argAdd(a, "color", ARG_STR, dc_string_new("white"));
    argAdd(a, "args", ARG_REST, KV_NULL);
    return a;
}

KFN_DESC(console_color) {
    return "Prints in color. Colors: red, green, yellow, blue, magenta, cyan, white";
}

static const char* color_code(const char* name) {
    const struct { const char* name; const char* code; } colors[] = {
        { "red", ANSI_RED },   { "green", ANSI_GREEN },     { "yellow", ANSI_YELLOW },
        { "blue", ANSI_BLUE }, { "magenta", ANSI_MAGENTA }, { "cyan", ANSI_CYAN },
    };
    for (size_t i = 0; name && i < sizeof colors / sizeof colors[0]; i++) {
        if (strcmp(name, colors[i].name) == 0) return colors[i].code;
    }
    return ANSI_WHITE;
}

KFN_FUN(console_color) {
    (void)ctx; (void)self;
    Args* a = kfn_console_color_args();
    if (!argsParse(a, args)) {
        argsFree(a);
        return KV_NULL;
    }
    KValue color = argNamed(a, "color");
    printf("%s", color_code(dc_is_string(color) ? dc_string_chars(color) : NULL));
    print_values(argRest(a));
    printf("%s\n", ANSI_RESET);
    argsFree(a);
    return KV_NULL;
}

// ============================================================================
// console.separator(width, char)
// ============================================================================

KFN_ARGS(console_separator) {
    Args* a = argsNew(2);
    argAdd(a, "width", ARG_NUM, kv_int(60));
    argAdd(a, "char", ARG_STR, dc_string_new("-"));
    return a;
}

KFN_DESC(console_separator) {
    return "Prints a divider line with the given width and character";
}

KFN_FUN(console_separator) {
    (void)ctx; (void)self;
    
    Args* a = kfn_console_separator_args();
    argsParse(a, args);
    
    int width = kv_value_to_int(argNamed(a, "width"));
    KValue char_obj = argNamed(a, "char");
    char ch = '-';
    if (dc_is_string(char_obj)) {
        const char* str = dc_string_chars(char_obj);
        if (str && strlen(str) > 0) ch = str[0];
    }
    
    for (int i = 0; i < width; i++) {
        printf("%c", ch);
    }
    printf("\n");
    
    argsFree(a);
    return KV_NULL;
}

// ============================================================================
// console.title(text)
// ============================================================================

KFN_ARGS(console_title) {
    Args* a = argsNew(1);
    argAdd(a, "text", ARG_STR, KV_NULL);
    return a;
}

KFN_DESC(console_title) {
    return "Prints a title inside a box";
}

KFN_FUN(console_title) {
    (void)ctx; (void)self;
    
    Args* a = kfn_console_title_args();
    
    if (!argsParse(a, args)) {
        printf("Error: %s\n", a->err);
        argsFree(a);
        return KV_NULL;
    }
    
    KValue text_obj = argNamed(a, "text");
    const char* title = !kv_is_null(text_obj) ? dc_string_chars(text_obj) : "Title";
    int len = strlen(title);
    int width = len + 4;
    
    printf("\n%s╔", ANSI_BOLD);
    for (int i = 0; i < width; i++) printf("═");
    printf("╗\n");
    printf("║  %s  ║\n", title);
    printf("╚");
    for (int i = 0; i < width; i++) printf("═");
    printf("╝%s\n\n", ANSI_RESET);
    
    argsFree(a);
    return KV_NULL;
}

// ============================================================================
// console.clear()
// ============================================================================

KFN_DESC(console_clear) {
    return "Clears the console";
}

KFN_FUN(console_clear) {
    (void)ctx; (void)self;
    (void)args;
    
    
    printf("\033[2J\033[H");
    fflush(stdout);
    return KV_NULL;
}

// ============================================================================
// console.timestamp(...args)
// ============================================================================

KFN_ARGS(console_timestamp) { return rest_args(); }

KFN_DESC(console_timestamp) {
    return "Prints with a timestamp [HH:MM:SS]";
}

KFN_FUN(console_timestamp) {
    (void)ctx; (void)self;
    Args* a = rest_args();
    argsParse(a, args);
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);   // localtime no es seguro entre hilos
    printf("%s[%02d:%02d:%02d]%s ", ANSI_DIM, t.tm_hour, t.tm_min, t.tm_sec, ANSI_RESET);
    print_values(argRest(a));
    printf("\n");
    argsFree(a);
    return KV_NULL;
}

// ============================================================================
// console.table(data)
// ============================================================================

KFN_ARGS(console_table) {
    Args* a = argsNew(1);
    argAdd(a, "data", ARG_ARR, KV_NULL);
    return a;
}

KFN_DESC(console_table) {
    return "Prints an array as a formatted table";
}

// Las columnas de una tabla de objetos: las claves del primero.
typedef struct {
    KValue object;
    const char** keys;
    size_t count, capacity;
} TableKeys;

static bool collect_key(const char* key, KValue value, void* ud) {
    (void)value;
    TableKeys* keys = ud;
    if (vm_hidden_field(keys->object, key)) return true;
    if (keys->count == keys->capacity) {
        size_t capacity = keys->capacity ? keys->capacity * 2 : 8;
        const char** grown = realloc(keys->keys, capacity * sizeof *grown);
        if (!grown) return false;
        keys->keys = grown;
        keys->capacity = capacity;
    }
    keys->keys[keys->count++] = key;
    return true;
}

// El texto de una celda (malloc). Con objetos, la fila 0 son las claves.
static char* table_cell(KValue array, const TableKeys* keys, size_t r, size_t c) {
    KValue cell = KV_NULL;
    if (keys) {
        if (r == 0) return strdup(keys->keys[c]);
        KValue row = dc_array_get(array, r - 1);
        if (dc_is_dict(row)) cell = vm_field_get(row, keys->keys[c]);
    } else {
        KValue row = dc_array_get(array, r);
        if (dc_is_array(row) && c < dc_array_len(row)) cell = dc_array_get(row, c);
    }
    if (kv_is_null(cell)) return strdup("");
    if (dc_is_string(cell)) return strdup(dc_string_chars(cell));
    if (kv_is_number(cell)) {
        char num[KV_NUMBER_TEXT_MAX];
        vm_concat_text(cell, num, sizeof num);
        return strdup(num);
    }
    if (vm_is_closure(cell)) return strdup("<function>");
    char* str = obj_to_string(cell);
    return str ? str : strdup("");
}

// Ancho en pantalla: los caracteres, no los bytes (UTF-8).
static int text_width(const char* text) {
    int width = 0;
    for (; *text; text++) width += ((unsigned char)*text & 0xC0) != 0x80;
    return width;
}

static void table_line(const int* widths, size_t cols, const char* left, const char* middle, const char* right) {
    printf("%s%s", ANSI_BOLD, left);
    for (size_t c = 0; c < cols; c++) {
        for (int i = 0; i < widths[c] + 2; i++) printf("─");
        if (c + 1 < cols) printf("%s", middle);
    }
    printf("%s%s\n", right, ANSI_RESET);
}

// Un arreglo de arreglos (la primera fila es la cabecera) o de objetos (las
// claves del primero son la cabecera).
KFN_FUN(console_table) {
    (void)ctx; (void)self;
    Args* a = kfn_console_table_args();
    if (!argsParse(a, args)) {
        printf("Error: %s\n", a->err);
        argsFree(a);
        return KV_NULL;
    }
    KValue array = argNamed(a, "data");
    if (!dc_is_array(array) || dc_array_len(array) == 0) {
        argsFree(a);
        return KV_NULL;
    }
    KValue first = dc_array_get(array, 0);
    TableKeys keys = { .object = first };
    size_t rows = dc_array_len(array), cols = 0;
    bool objects = dc_is_dict(first);
    if (objects) {
        dc_dict_foreach(first, collect_key, &keys);
        cols = keys.count;
        rows += 1;   // la cabecera
    } else if (dc_is_array(first)) {
        cols = dc_array_len(first);
    }
    int* widths = cols ? calloc(cols, sizeof *widths) : NULL;
    if (!widths) {
        free(keys.keys);
        argsFree(a);
        return KV_NULL;
    }
    const TableKeys* header = objects ? &keys : NULL;
    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < cols; c++) {
            char* str = table_cell(array, header, r, c);
            int width = text_width(str);
            if (width > widths[c]) widths[c] = width;
            free(str);
        }
    }
    table_line(widths, cols, "┌", "┬", "┐");
    for (size_t r = 0; r < rows; r++) {
        printf("%s│%s", ANSI_BOLD, ANSI_RESET);
        for (size_t c = 0; c < cols; c++) {
            char* str = table_cell(array, header, r, c);
            printf(" %s%s", r == 0 ? ANSI_CYAN : "", str);
            for (int i = text_width(str); i < widths[c]; i++) printf(" ");
            printf(" %s%s│%s", ANSI_RESET, ANSI_BOLD, ANSI_RESET);
            free(str);
        }
        printf("\n");
        if (r == 0 && rows > 1) table_line(widths, cols, "├", "┼", "┤");
    }
    table_line(widths, cols, "└", "┴", "┘");
    free(widths);
    free(keys.keys);
    argsFree(a);
    return KV_NULL;
}

// ============================================================================
// console.progress(current, total, width)
// ============================================================================

KFN_ARGS(console_progress) {
    Args* a = argsNew(3);
    argAdd(a, "current", ARG_NUM, KV_NULL);
    argAdd(a, "total", ARG_NUM, KV_NULL);
    argAdd(a, "width", ARG_NUM, kv_int(40));
    return a;
}

KFN_DESC(console_progress) {
    return "Shows a progress bar";
}

KFN_FUN(console_progress) {
    (void)ctx; (void)self;
    
    Args* a = kfn_console_progress_args();
    
    if (!argsParse(a, args)) {
        printf("Error: %s\n", a->err);
        argsFree(a);
        return KV_NULL;
    }
    
    int current = kv_value_to_int(argNamed(a, "current"));
    int total = kv_value_to_int(argNamed(a, "total"));
    int width = kv_value_to_int(argNamed(a, "width"));
    
    if (total <= 0) total = 1;
    
    float percentage = (float)current / total;
    int filled = (int)(percentage * width);
    
    printf("\r[");
    for (int i = 0; i < width; i++) {
        if (i < filled) {
            printf("%s█%s", ANSI_GREEN, ANSI_RESET);
        } else {
            printf("░");
        }
    }
    printf("] %3d%%", (int)(percentage * 100));
    fflush(stdout);
    
    if (current >= total) printf("\n");
    
    argsFree(a);
    return KV_NULL;
}

// ============================================================================
// console.json(object)
// ============================================================================

KFN_ARGS(console_json) {
    Args* a = argsNew(1);
    argAdd(a, "object", ARG_ANY, KV_NULL);
    return a;
}

KFN_DESC(console_json) {
    return "Prints an object as colored JSON";
}

KFN_FUN(console_json) {
    (void)ctx; (void)self;
    
    Args* a = kfn_console_json_args();
    
    if (!argsParse(a, args)) {
        argsFree(a);
        return KV_NULL;
    }
    
    KValue obj = argNamed(a, "object");
    if (kv_is_null(obj)) {
        printf("null\n");
        argsFree(a);
        return KV_NULL;
    }
    
    uint8_t type = kv_type(obj);
    
    if (type == TYPE_NUM || type == TYPE_NUMFL) {
        char num[KV_NUMBER_TEXT_MAX];
        vm_concat_text(obj, num, sizeof num);
        printf("%s%s%s\n", ANSI_YELLOW, num, ANSI_RESET);
    } else if (type == TYPE_STRING) {
        printf("%s\"%s\"%s\n", ANSI_GREEN, dc_string_chars(obj), ANSI_RESET);
    } else if (type == TYPE_ARRAY) {
        size_t size = dc_array_len(obj);
        printf("[\n");
        for (size_t i = 0; i < size; i++) {
            printf("  ");
            KValue item = dc_array_get(obj, i);
            char* str = obj_to_string(item);
            printf("%s", str);
            free(str);
            if (i < size - 1) printf(",");
            printf("\n");
        }
        printf("]\n");
    } else {
        printf("{...}\n");
    }
    
    argsFree(a);
    return KV_NULL;
}

// ============================================================================
// Programas de terminal: escribir sin salto de línea, stderr, leer una
// línea, terminal o no, ancho y teclas (kintsugictl y demonio están escritos con
// esto). En el demonio no hay terminal: input y key dan null.
// ============================================================================

#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>

KFN_ARGS(console_write) { return rest_args(); }
KFN_DESC(console_write) { return "Prints values separated by spaces, without a line break at the end"; }
KFN_FUN(console_write) {
    (void)ctx; (void)self;
    Args* a = rest_args();
    argsParse(a, args);
    print_values(argRest(a));
    fflush(stdout);
    argsFree(a);
    return KV_NULL;
}

// A stderr (en el demonio, al registro como lo demás).
static void stderr_values(KContext* ctx, KValue args, const char* end) {
    Args* a = rest_args();
    argsParse(a, args);
    FILE* previous = console_out;
    if (!kvm_in_daemon(kctx_vm(ctx))) {
        fflush(console_out ? console_out : stdout);
        console_out = stderr;
    }
    print_values(argRest(a));
    printf("%s", end);
    fflush(stderr);
    console_out = previous;
    argsFree(a);
}

KFN_ARGS(console_stderr) { return rest_args(); }
KFN_DESC(console_stderr) { return "Prints values separated by spaces to stderr, with a line break"; }
KFN_FUN(console_stderr) {
    (void)self;
    stderr_values(ctx, args, "\n");
    return KV_NULL;
}

KFN_ARGS(console_stderr_write) { return rest_args(); }
KFN_DESC(console_stderr_write) { return "Prints values to stderr without a line break at the end"; }
KFN_FUN(console_stderr_write) {
    (void)self;
    stderr_values(ctx, args, "");
    return KV_NULL;
}

static int stream_fd(KValue v) {
    const char* s = dc_is_string(v) ? dc_string_chars(v) : "stdout";
    if (strcmp(s, "stdin") == 0) return STDIN_FILENO;
    if (strcmp(s, "stderr") == 0) return STDERR_FILENO;
    return STDOUT_FILENO;
}

KFN_ARGS(console_tty) {
    Args* a = argsNew(1);
    argAdd(a, "stream", ARG_STR, dc_string_new("stdout"));
    return a;
}
KFN_DESC(console_tty) { return "true if \"stdin\", \"stdout\" (the default) or \"stderr\" is a terminal"; }
KFN_FUN(console_tty) {
    (void)self;
    if (kvm_in_daemon(kctx_vm(ctx))) return KV_FALSE;
    KValue first = kfn_arg(args, 0);
    return kv_bool(isatty(stream_fd(first)));
}

KFN_DESC(console_width) { return "Columns of the terminal (80 if it is not a terminal)"; }
KFN_FUN(console_width) {
    (void)args; (void)self;
    struct winsize w;
    if (!kvm_in_daemon(kctx_vm(ctx)) && ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) return kv_int(w.ws_col);
    return kv_int(80);
}

// ---------------------------------------------------------------- input

KFN_ARGS(console_input) {
    Args* a = argsNew(2);
    argAdd(a, "prompt", ARG_STR, dc_string_new(""));
    argAdd(a, "options", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(console_input) {
    return "Reads a line from stdin, without the line break (null at the end of the input). "
           "The prompt goes to stderr; {hidden: true} does not show what is typed";
}
KFN_FUN(console_input) {
    (void)self;
    if (kvm_in_daemon(kctx_vm(ctx))) return KV_NULL;
    KValue prompt = kfn_arg(args, 0);
    KValue options = kfn_arg(args, 1);
    bool hidden = dc_is_dict(options) && kv_is_true(dc_dict_get(options, "hidden"));
    fflush(stdout);
    if (dc_is_string(prompt) && dc_string_len(prompt) > 0) {
        fputs(dc_string_chars(prompt), stderr);
        fflush(stderr);
    }
    bool terminal = isatty(STDIN_FILENO);
    struct termios before, now;
    if (hidden && terminal && tcgetattr(STDIN_FILENO, &before) == 0) {
        now = before;
        now.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &now);
    } else {
        hidden = false;
    }
    char* line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, stdin);
    if (hidden) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &before);
        fputc('\n', stderr);
    }
    if (n < 0) {
        free(line);
        return KV_NULL;
    }
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
    KValue result = dc_string_new(line);
    if (hidden) explicit_bzero(line, cap);
    free(line);
    return result;
}

// ---------------------------------------------------------------- teclas

static struct termios raw_saved;
static bool raw_on = false;
static pthread_mutex_t raw_lock = PTHREAD_MUTEX_INITIALIZER;

static void raw_restore(void) {
    pthread_mutex_lock(&raw_lock);
    if (raw_on) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw_saved);
        raw_on = false;
    }
    pthread_mutex_unlock(&raw_lock);
}

KFN_ARGS(console_raw) {
    Args* a = argsNew(1);
    argAdd(a, "on", ARG_ANY, KV_TRUE);
    return a;
}
KFN_DESC(console_raw) {
    return "Keys one by one, without showing them (console.raw(false) goes back; also at exit). "
           "false if stdin is not a terminal";
}
KFN_FUN(console_raw) {
    (void)self;
    KValue on = dc_is_array(args) && dc_array_len(args) > 0 ? dc_array_get(args, 0) : KV_TRUE;
    if (!kv_is_true(on)) {
        raw_restore();
        return KV_TRUE;
    }
    if (kvm_in_daemon(kctx_vm(ctx)) || !isatty(STDIN_FILENO)) return KV_FALSE;
    pthread_mutex_lock(&raw_lock);
    bool ok = true;
    if (!raw_on) {
        static bool registered = false;
        if (!registered) {
            atexit(raw_restore);
            registered = true;
        }
        ok = tcgetattr(STDIN_FILENO, &raw_saved) == 0;
        if (ok) {
            struct termios t = raw_saved;
            t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
            t.c_cc[VMIN] = 0;
            t.c_cc[VTIME] = 0;
            ok = tcsetattr(STDIN_FILENO, TCSAFLUSH, &t) == 0;
            raw_on = ok;
        }
    }
    pthread_mutex_unlock(&raw_lock);
    return kv_bool(ok);
}

KFN_ARGS(console_key) {
    Args* a = argsNew(1);
    argAdd(a, "seconds", ARG_NUM, kv_int(0));
    return a;
}
KFN_DESC(console_key) {
    return "Waits up to `seconds` for a key (after console.raw()): \"up\", \"down\", \"left\", \"right\", "
           "\"enter\", \"escape\", \"backspace\" or the character; null if none was pressed";
}
KFN_FUN(console_key) {
    (void)self;
    if (kvm_in_daemon(kctx_vm(ctx))) return KV_NULL;
    KValue s = kfn_arg(args, 0);
    double seconds = kv_is_number(s) ? kv_to_number(s) : 0;
    int ms = seconds > 0 ? (int)(seconds * 1000) : 0;
    fflush(stdout);
    struct pollfd pf = { STDIN_FILENO, POLLIN, 0 };
    if (poll(&pf, 1, ms) <= 0) return KV_NULL;
    char k[16];
    ssize_t n = read(STDIN_FILENO, k, sizeof k - 1);
    if (n <= 0) return KV_NULL;
    k[n] = '\0';
    if (n >= 3 && k[0] == 0x1b && k[1] == '[') {
        switch (k[2]) {
            case 'A': return dc_string_new("up");
            case 'B': return dc_string_new("down");
            case 'C': return dc_string_new("right");
            case 'D': return dc_string_new("left");
            default: return dc_string_new("escape");
        }
    }
    if (n == 1 && k[0] == 0x1b) return dc_string_new("escape");
    if (n == 1 && (k[0] == '\n' || k[0] == '\r')) return dc_string_new("enter");
    if (n == 1 && (k[0] == 0x7f || k[0] == 0x08)) return dc_string_new("backspace");
    return dc_string_new(k);
}
