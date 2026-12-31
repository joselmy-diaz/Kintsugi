// El depurador: lo que mira la VM en cada instrucción (VmDebug) y lo que se dicen él y el
// programa que lo maneja, en JSON por líneas, por dos archivos de una carpeta: `orders`, lo que
// le piden, y `events`, lo que contesta y lo que pasa. Las órdenes, en docs/vm/DEBUG.md.
//
// Todo ocurre en el hilo de la VM: parada es que no vuelve de place(), leyendo órdenes.
#define _GNU_SOURCE
#include "debugger.h"
#include "bytecode.h"
#include "utils/json.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MARK_LINE  1          // aquí empieza una línea
#define MARK_BREAK 2          // y hay un punto de parada
#define FRAMES_MAX 200
#define VALUES_MAX 200        // de una vez: el resto se pide con `from`
#define TEXT_MAX   200        // letras de un valor en la lista
#define ORDERS_MAX (8u * 1024 * 1024)
#define LOOK_MS    20         // cada cuánto se miran las órdenes sin estar parado

enum { GO, PAUSE, OVER, IN, OUT };

static struct {
    VmDebug hook;
    bool open, stopped;
    int orders, events;
    char* pending;             // lo leído de `orders` sin su final de línea
    size_t npending;
    long long looked;
    uint8_t* marks;
    int mode;
    size_t depth, pc;          // dónde se paró, para saber si ya es otra línea
    uint32_t line;
    size_t shown_pc;           // el pc de la función de arriba, parada
    KValue* refs;              // los valores que se pueden abrir: prestados, solo mientras está parada
    size_t nrefs, cap_refs;
} g;

// ---------------------------------------------------------------- lo que cuenta

// Solo ASCII (\u00e9): así quien lee por trozos no parte una letra, y las posiciones son bytes.
static void ascii(JsonBuf* out, const char* s, size_t len) {
    for (size_t i = 0; i < len;) {
        size_t from = i;
        while (i < len && (unsigned char)s[i] < 0x80) i++;
        json_buf_put(out, s + from, i - from);
        if (i == len) break;
        unsigned char c = (unsigned char)s[i];
        size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        uint32_t code = n == 1 ? 0xFFFD : c & (0xFFu >> (n + 1));
        size_t k = 1;
        for (; k < n && i + k < len && ((unsigned char)s[i + k] & 0xC0) == 0x80; k++) code = code << 6 | ((unsigned char)s[i + k] & 0x3F);
        if (k < n || code > 0x10FFFF) code = 0xFFFD;
        i += k;
        if (code > 0xFFFF) json_buf_printf(out, "\\u%04x\\u%04x", 0xD800 + ((code - 0x10000) >> 10), 0xDC00 + ((code - 0x10000) & 0x3FF));
        else json_buf_printf(out, "\\u%04x", code);
    }
}

static void send(JsonBuf* text) {
    JsonBuf plain, *b = &plain;
    json_buf_init(b);
    if (text->data) ascii(b, text->data, text->len);
    json_buf_free(text);
    json_buf_puts(b, "\n");
    size_t done = 0;
    while (b->data && done < b->len) {
        ssize_t n = write(g.events, b->data + done, b->len - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += (size_t)n;
    }
    json_buf_free(b);
}

static bool where(const VM* vm, size_t pc, uint32_t* line, const char** file) {
    *line = 0;
    *file = NULL;
    return bcDebugWhere(vm->bytecode->debug, pc, line, file) && *file;
}

// "$1$twice" (de un módulo) -> "twice"
static const char* plain_name(const char* name) {
    if (name && name[0] == '$') {
        const char* end = name + 1;
        while (*end >= '0' && *end <= '9') end++;
        if (end > name + 1 && *end == '$') return end + 1;
    }
    return name;
}

// El pc de la función del marco: 0, la que se ejecuta; k, quien llamó a la k - 1.
static size_t frame_pc(const VM* vm, size_t frame) {
    if (frame == 0) return g.shown_pc;
    size_t back = vm->call_stack[vm->call_depth - frame].return_pc;
    return back ? back - 1 : 0;
}

static void put_stack(JsonBuf* b, VM* vm) {
    json_buf_puts(b, "[");
    for (size_t i = 0; i <= vm->call_depth && i < FRAMES_MAX; i++) {
        uint32_t line;
        const char* file;
        size_t pc = frame_pc(vm, i);
        const BcDebugFunction* fn = bcDebugFunctionAt(vm->bytecode->debug, pc);
        where(vm, pc, &line, &file);
        json_buf_puts(b, i ? ",{\"function\":" : "{\"function\":");
        json_put_string(b, i == vm->call_depth ? "(program)" : fn && fn->name ? plain_name(fn->name) : "(anonymous)");
        json_buf_puts(b, ",\"file\":");
        json_put_string(b, file ? file : "");
        json_buf_printf(b, ",\"line\":%u}", line);
    }
    json_buf_puts(b, "]");
}

// Un trozo de texto entre comillas, sin cortar una letra por la mitad.
static void put_piece(JsonBuf* out, const char* text, size_t max) {
    size_t n = strnlen(text, max + 1);
    bool cut = n > max;
    if (cut) for (n = max; n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80; n--) {}
    char* piece = strndup(text, n);
    if (piece) json_put_string(out, piece);
    free(piece);
    if (cut) json_buf_puts(out, "…");
}

static void describe(JsonBuf* out, KValue v, int depth);

typedef struct { JsonBuf* out; int n; } Preview;

static bool preview_field(const char* key, KValue value, void* ud) {
    Preview* p = ud;
    if (p->n == 4 || p->out->len > TEXT_MAX) { json_buf_puts(p->out, ", …"); return false; }
    if (p->n++) json_buf_puts(p->out, ", ");
    json_buf_printf(p->out, "%.40s: ", key);
    describe(p->out, value, 1);
    return true;
}

// Un valor en una línea: 3, "text", [1, 2, …], {name: "a", …}
static void describe(JsonBuf* out, KValue v, int depth) {
    if (kv_is_null(v)) { json_buf_puts(out, "null"); return; }
    if (dc_is_string(v)) { put_piece(out, dc_string_chars(v), depth ? 24 : TEXT_MAX); return; }
    if (vm_is_native(v) || kv_type(v) == TYPE_USER_FUNCTION || !kv_is_null(vm_closure_function(v))) {
        json_buf_puts(out, "function");
        return;
    }
    if (dc_is_array(v)) {
        uint32_t n = dc_array_len(v);
        if (depth) { json_buf_printf(out, n ? "[… %u]" : "[]", n); return; }
        json_buf_puts(out, "[");
        for (uint32_t i = 0; i < n; i++) {
            if (i) json_buf_puts(out, ", ");
            if (i == 8 || out->len > TEXT_MAX) { json_buf_puts(out, "…"); break; }
            describe(out, dc_array_get(v, i), 1);
        }
        json_buf_puts(out, "]");
        return;
    }
    if (dc_is_dict(v)) {
        if (depth) { json_buf_puts(out, dc_dict_count(v) ? "{…}" : "{}"); return; }
        Preview p = { out, 0 };
        json_buf_puts(out, "{");
        dc_dict_foreach(v, preview_field, &p);
        json_buf_puts(out, "}");
        return;
    }
    char text[128];
    vm_concat_text(v, text, sizeof text);
    json_buf_puts(out, text);
}

// El número con el que se pide lo de dentro, o 0 si no tiene nada.
static size_t reference(KValue v) {
    bool inside = (dc_is_array(v) && dc_array_len(v)) ||
                  (dc_is_dict(v) && dc_dict_count(v) && !vm_is_native(v) && kv_is_null(vm_closure_function(v)));
    if (!inside) return 0;
    if (g.nrefs == g.cap_refs) {
        size_t cap = g.cap_refs ? g.cap_refs * 2 : 64;
        KValue* grown = realloc(g.refs, cap * sizeof *grown);
        if (!grown) return 0;
        g.refs = grown;
        g.cap_refs = cap;
    }
    g.refs[g.nrefs++] = v;
    return g.nrefs;
}

static void put_value(JsonBuf* b, bool* first, const char* name, KValue v) {
    JsonBuf text;
    json_buf_init(&text);
    describe(&text, v, 0);
    json_buf_puts(b, *first ? "{\"name\":" : ",{\"name\":");
    *first = false;
    json_put_string(b, name);
    json_buf_puts(b, ",\"text\":");
    json_put_string(b, text.data ? text.data : "");
    const char* type = kv_is_null(v) ? "null" : dc_is_string(v) ? "text" : dc_is_array(v) ? "array" :
                       kv_is_number(v) ? "number" : kv_type(v) == TYPE_BOOL_T || kv_type(v) == TYPE_BOOL_F ? "bool" :
                       text.data && strcmp(text.data, "function") == 0 ? "function" : "object";
    json_buf_printf(b, ",\"type\":\"%s\",\"ref\":%zu}", type, reference(v));
    json_buf_free(&text);
}

typedef struct { JsonBuf* b; bool first, globals; size_t from, at; } Fields;

static bool put_field(const char* key, KValue value, void* ud) {
    Fields* f = ud;
    if (f->globals) {
        // Las funciones del programa y lo que guarda el compilador no son variables.
        const char* name = plain_name(key);
        if (name[0] == '$' || vm_is_native(value) || kv_type(value) == TYPE_USER_FUNCTION) return true;
        put_value(f->b, &f->first, name, value);
        return true;
    }
    size_t at = f->at++;
    if (at < f->from) return true;
    if (at >= f->from + VALUES_MAX) return false;
    put_value(f->b, &f->first, key, value);
    return true;
}

static void send_scopes(VM* vm, size_t frame) {
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"event\":\"scopes\",\"frame\":%zu,\"locals\":[", frame);
    if (frame < vm->call_depth) {
        const CallFrame* f = &vm->call_stack[vm->call_depth - 1 - frame];
        const BcDebugFunction* fn = bcDebugFunctionAt(vm->bytecode->debug, frame_pc(vm, frame));
        bool first = true;
        for (uint32_t i = 0; fn && fn->locals && i < fn->nlocals && i < f->nlocals; i++) {
            const char* name = fn->locals[i];
            if (!name || !*name || name[0] == '$') continue;
            KValue v = vm->locals[f->locals_base + i];
            if (name[0] == '&') {      // en su caja; antes de crearla, sin ella
                name++;
                if (dc_is_array(v) && dc_array_len(v) <= 1) v = dc_array_len(v) ? dc_array_get(v, 0) : KV_NULL;
            }
            if (name[0] != '$') put_value(&b, &first, name, v);
        }
    }
    json_buf_puts(&b, "],\"globals\":[");
    Fields all = { .b = &b, .first = true, .globals = true };
    KValue globals = kv_is_null(vm->globals) ? vm->context : vm->globals;
    if (dc_is_dict(globals)) dc_dict_foreach(globals, put_field, &all);
    json_buf_puts(&b, "]}");
    send(&b);
}

static void send_values(int64_t ref, int64_t from) {
    if (ref < 1 || (size_t)ref > g.nrefs || from < 0) return;
    KValue v = g.refs[ref - 1];
    bool list = dc_is_array(v);
    size_t total = list ? dc_array_len(v) : dc_dict_count(v);
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"event\":\"values\",\"ref\":%lld,\"from\":%lld,\"total\":%zu,\"values\":[", (long long)ref, (long long)from, total);
    if (list) {
        bool first = true;
        for (size_t i = (size_t)from; i < total && i < (size_t)from + VALUES_MAX; i++) {
            char name[24];
            snprintf(name, sizeof name, "%zu", i);
            put_value(&b, &first, name, dc_array_get(v, (uint32_t)i));
        }
    } else {
        Fields f = { .b = &b, .first = true, .from = (size_t)from };
        dc_dict_foreach(v, put_field, &f);
    }
    json_buf_puts(&b, "]}");
    send(&b);
}

// ---------------------------------------------------------------- las líneas

// El pc por el que pasa de verdad la entrada i: el cuerpo de una función empieza detrás de su
// OP_ENTER (y OP_REST), que nunca se ejecutan. NO_PC si ahí ya empieza otra línea.
#define NO_PC SIZE_MAX
static size_t entry_pc(const BcStruct* bc, size_t i) {
    const BcDebug* d = bc->debug;
    size_t pc = d->lines[i].pc;
    const BcDebugFunction* fn = bcDebugFunctionAt(d, pc);
    if (!fn || fn->start != pc) return pc;
    size_t body = pc + BC_ENTER_SIZE;
    if (body < bc->buffer->head && (uint8_t)bc->buffer->buffer[body] == OP_REST) body++;
    return i + 1 < d->nlines && d->lines[i + 1].pc <= body ? NO_PC : body;
}

// Una línea que solo salta (la llave que cierra un bucle) no es un paso.
static void mark_lines(const BcStruct* bc) {
    for (size_t i = 0; i < bc->debug->nlines; i++) {
        size_t pc = entry_pc(bc, i);
        if (pc < g.hook.size && (uint8_t)bc->buffer->buffer[pc] != OP_JMP) g.marks[pc] |= MARK_LINE;
    }
}

// Un punto en una línea sin código va a la siguiente que lo tenga. En cada función con código en
// esa línea se para una vez: en su primera instrucción. Devuelve la línea, o 0.
static uint32_t set_break(const BcStruct* bc, const char* file, uint32_t asked) {
    const BcDebug* d = bc->debug;
    uint32_t line = 0;
    for (size_t i = 0; i < d->nlines; i++) {
        const BcDebugLine* l = &d->lines[i];
        if (l->line >= asked && (!line || l->line < line) && strcmp(d->files[l->file], file) == 0 && entry_pc(bc, i) != NO_PC)
            line = l->line;
    }
    const BcDebugFunction* before = NULL;
    bool any = false;
    for (size_t i = 0; line && i < d->nlines; i++) {     // por pc: las de una función van seguidas
        const BcDebugLine* l = &d->lines[i];
        size_t pc = l->line == line && strcmp(d->files[l->file], file) == 0 ? entry_pc(bc, i) : NO_PC;
        if (pc >= g.hook.size) continue;
        const BcDebugFunction* fn = bcDebugFunctionAt(d, pc);
        if (any && fn == before) continue;
        g.marks[pc] |= MARK_BREAK;
        before = fn;
        any = true;
    }
    return line;
}

typedef struct { const BcStruct* bc; JsonBuf* b; bool first; } Breaks;

static bool breaks_of_file(const char* path, KValue lines, void* ud) {
    Breaks* k = ud;
    char real[PATH_MAX];
    const char* file = realpath(path, real) ? real : path;
    json_buf_puts(k->b, k->first ? "" : ",");
    k->first = false;
    json_put_string(k->b, path);
    json_buf_puts(k->b, ":[");
    for (uint32_t i = 0; dc_is_array(lines) && i < dc_array_len(lines); i++) {
        KValue n = dc_array_get(lines, i);
        double asked = kv_is_number(n) ? kv_to_number(n) : 0;
        uint32_t line = asked >= 1 && asked < UINT32_MAX ? set_break(k->bc, file, (uint32_t)asked) : 0;
        json_buf_printf(k->b, "%s[%.0f,%u]", i ? "," : "", asked, line);
    }
    json_buf_puts(k->b, "]");
    return true;
}

static void set_breaks(const VM* vm, KValue files) {
    for (size_t i = 0; i < g.hook.size; i++) g.marks[i] &= (uint8_t)~MARK_BREAK;
    JsonBuf b;
    json_buf_init(&b);
    json_buf_puts(&b, "{\"event\":\"breakpoints\",\"files\":{");
    Breaks k = { vm->bytecode, &b, true };
    if (dc_is_dict(files)) dc_dict_foreach(files, breaks_of_file, &k);
    json_buf_puts(&b, "}}");
    send(&b);
}

// ---------------------------------------------------------------- las órdenes

static void go(int mode) {
    g.mode = mode;
    // Por pasos, también al volver de la función: eso no lo marca ninguna línea.
    g.hook.watch = MARK_BREAK | (mode == GO ? 0 : VM_DEBUG_ANY);
    g.stopped = false;
    g.nrefs = 0;
}

static void obey(VM* vm, const char* text, size_t len) {
    KValue o = KV_NULL;
    if (!json_parse(text, len, &o, NULL, 0) || !dc_is_dict(o)) { dc_release(o); return; }
    const char* what = json_get_string(o, "do");
    int64_t n = 0, from = 0;
    if (!what) what = "";
    if (strcmp(what, "breakpoints") == 0) set_breaks(vm, dc_dict_get(o, "files"));
    else if (strcmp(what, "pause") == 0) { if (!g.stopped) go(PAUSE); }
    else if (!g.stopped) {}                 // lo demás, solo parada
    else if (strcmp(what, "continue") == 0) go(GO);
    else if (strcmp(what, "over") == 0) go(OVER);
    else if (strcmp(what, "in") == 0) go(IN);
    else if (strcmp(what, "out") == 0) go(OUT);
    else if (strcmp(what, "scopes") == 0) { json_get_int(o, "frame", &n); if (n >= 0) send_scopes(vm, (size_t)n); }
    else if (strcmp(what, "values") == 0 && json_get_int(o, "ref", &n)) { json_get_int(o, "from", &from); send_values(n, from); }
    dc_release(o);
}

// Lo nuevo de `orders`. Si quien la maneja borró la carpeta, un programa parado acaba ahí, sin ejecutar
// nada más, y uno que corre sigue sin depurador.
static void read_orders(VM* vm) {
    char part[4096];
    ssize_t n;
    while ((n = read(g.orders, part, sizeof part)) > 0) {
        char* grown = g.npending + (size_t)n > ORDERS_MAX ? NULL : realloc(g.pending, g.npending + (size_t)n);
        if (!grown) { g.npending = 0; continue; }
        g.pending = grown;
        memcpy(g.pending + g.npending, part, (size_t)n);
        g.npending += (size_t)n;
    }
    size_t start = 0;
    char* end;
    while (start < g.npending && (end = memchr(g.pending + start, '\n', g.npending - start))) {
        size_t len = (size_t)(end - (g.pending + start));
        obey(vm, g.pending + start, len);
        start += len + 1;
    }
    if (start) memmove(g.pending, g.pending + start, g.npending -= start);
    struct stat st;
    if (fstat(g.orders, &st) != 0 || st.st_nlink == 0) {
        if (g.stopped) _exit(1);
        for (size_t i = 0; i < g.hook.size; i++) g.marks[i] &= (uint8_t)~MARK_BREAK;
        go(GO);
    }
}

static void wait_orders(VM* vm) {
    fflush(stdout);                 // lo que ya escribió el programa, a la vista
    g.stopped = true;
    while (g.stopped) {
        read_orders(vm);
        if (g.stopped) nanosleep(&(struct timespec){ .tv_nsec = 5000000 }, NULL);
    }
}

static void stop(VM* vm, size_t pc, const char* reason, const char* message) {
    const char* file;
    where(vm, pc, &g.line, &file);
    g.depth = vm->call_depth;
    g.pc = g.shown_pc = pc;
    g.nrefs = 0;
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"event\":\"stopped\",\"reason\":\"%s\",\"file\":", reason);
    json_put_string(&b, file ? file : "");
    json_buf_printf(&b, ",\"line\":%u,\"message\":", g.line);
    json_put_string(&b, message);
    json_buf_puts(&b, ",\"stack\":");
    put_stack(&b, vm);
    json_buf_puts(&b, "}");
    send(&b);
    wait_orders(vm);
}

// ---------------------------------------------------------------- lo que llama la VM

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void turn(VM* vm, VmDebug* d) {
    (void)d;
    long long now = now_ms();
    if (now - g.looked < LOOK_MS) return;
    g.looked = now;
    read_orders(vm);
}

static void place(VM* vm, VmDebug* d) {
    size_t pc = vm->pc;
    uint8_t mark = d->marks[pc];
    if (mark & MARK_BREAK) { stop(vm, pc, "breakpoint", ""); return; }
    if (g.mode == PAUSE) { stop(vm, pc, "pause", ""); return; }
    if (vm->call_depth < g.depth && (g.mode == OVER || g.mode == IN || g.mode == OUT)) { stop(vm, pc, "step", ""); return; }
    if (!(mark & MARK_LINE) || g.mode == GO || g.mode == OUT || (g.mode == OVER && vm->call_depth != g.depth)) return;
    uint32_t line;
    const char* file;
    // La misma línea no cuenta, salvo que sea otra vuelta de un bucle.
    if (where(vm, pc, &line, &file) && (line != g.line || vm->call_depth != g.depth || pc <= g.pc)) stop(vm, pc, "step", "");
}

static void failed(VM* vm, VmDebug* d, size_t pc, const char* message) {
    (void)d;
    if (!g.stopped) stop(vm, pc, "error", message);
}

// ---------------------------------------------------------------- empezar y terminar

static int open_in(const char* folder, const char* name, int flags) {
    char path[PATH_MAX];
    if ((size_t)snprintf(path, sizeof path, "%s/%s", folder, name) >= sizeof path) return -1;
    return open(path, flags | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
}

bool debugger_open(const char* folder) {
    struct stat st;
    // Quien escriba ahí maneja el programa y ve sus valores.
    if (stat(folder, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) {
        fprintf(stderr, "❌ --control needs a folder of yours that nobody else can open (chmod 700): %s\n", folder);
        return false;
    }
    g.orders = open_in(folder, "orders", O_RDONLY);
    g.events = open_in(folder, "events", O_WRONLY | O_APPEND);
    if (g.orders < 0 || g.events < 0) {
        fprintf(stderr, "❌ could not write in %s: %s\n", folder, strerror(errno));
        return false;
    }
    g.open = true;
    return true;
}

void debugger_attach(VM* vm) {
    const BcStruct* bc = vm->bytecode;
    if (!g.open || !bc->debug) return;
    g.hook = (VmDebug){ .size = bc->buffer->head, .place = place, .turn = turn, .error = failed };
    g.marks = calloc(g.hook.size ? g.hook.size : 1, 1);
    if (!g.marks) return;
    g.hook.marks = g.marks;
    mark_lines(bc);
    wait_orders(vm);
    vm->debug = &g.hook;
}

void debugger_end(int code) {
    if (!g.open) return;
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"event\":\"exited\",\"code\":%d}", code);
    send(&b);
    close(g.orders);
    close(g.events);
    free(g.marks);
    free(g.pending);
    free(g.refs);
    memset(&g, 0, sizeof g);
}
