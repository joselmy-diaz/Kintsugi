#include "TokenClassifier.h"
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>

// Las tablas, iguales para todos los programas: se crean una vez.
#define SPELLINGS_MAX 128
static struct {
    KValue symbols;    // símbolo -> token o bloque
    KValue keywords;   // palabra clave -> token
    // Cómo se escribe cada token sin valor (';', 'while'...): para los errores.
    struct { int kind; char text[16]; } spellings[SPELLINGS_MAX];
    int spelling_count;
} g_tables = { .symbols = KV_NULL, .keywords = KV_NULL };

// Los nombres de los archivos leídos (para siempre: los usa la depuración).
static struct { char** names; uint16_t count; } g_files;

// Lo que se escanea ahora (buffer NULL: nada). Solo el hilo que compila.
static TokenPosition g_position;

// Por dónde va el compilador: el sitio de los errores que no traen uno.
static struct {
    KValue here;       // un token, con su referencia
    size_t warnings;   // avisos dados desde que empezó el proceso
} g_report = { .here = KV_NULL };

// ==================== TIPOS EN LA ARENA (fase 14) ====================

static void token_destroy(void* obj, KValue self) {
    (void)self;
    Token* t = obj;
    dc_release(t->value);
    t->value = KV_NULL;
}

static pthread_once_t g_types_once = PTHREAD_ONCE_INIT;

static void register_types(void) {
    dc_init();
    dc_type_register(TYPE_BLOCK, sizeof(Block), NULL, NULL, "block");
    dc_type_register(TYPE_TOKEN, sizeof(Token), token_destroy, NULL, "token");
}

static void interpreter_types_init(void) { pthread_once(&g_types_once, register_types); }

// ==================== POSICIÓN DE LOS TOKENS ====================
// La línea se cuenta en el búfer que se escanea: los saltos hasta el último
// carácter leído (sin él: es el que cerró el token).

static void files_free(void) {
    for (uint16_t i = 0; i < g_files.count; i++) free(g_files.names[i]);
    free(g_files.names);
    g_files.names = NULL;
    g_files.count = 0;
}

static uint16_t file_index(const char* file) {
    if (!file) file = "";
    for (uint16_t i = 0; i < g_files.count; i++)
        if (strcmp(g_files.names[i], file) == 0) return i;
    if (g_files.count == UINT16_MAX) return 0;
    char** grown = realloc(g_files.names, (g_files.count + 1u) * sizeof *grown);
    char* copy = strdup(file);
    if (!grown || !copy) {
        free(copy);
        if (grown) g_files.names = grown;
        return 0;
    }
    if (!g_files.names) atexit(files_free);
    g_files.names = grown;
    g_files.names[g_files.count] = copy;
    return g_files.count++;
}

const char* token_file_name(uint16_t index) {
    return index < g_files.count ? g_files.names[index] : NULL;
}

static uint32_t current_line(void) {
    DcBuffer* b = g_position.buffer;
    if (!b) return 0;
    size_t end = b->tail > 0 ? b->tail - 1 : 0;
    if (end > b->head) end = b->head;
    for (; g_position.counted < end; g_position.counted++)
        if (b->buffer[g_position.counted] == '\n') g_position.line++;
    return g_position.line + 1;
}

TokenPosition token_position_begin(KValue buffer, const char* file) {
    TokenPosition previous = g_position;
    DcBuffer* b = dc_buffer_ptr(buffer);
    uint32_t base = 0;
    uint16_t index;
    if (g_position.buffer) {
        // Dentro de otro: el texto de dentro termina en la línea de fuera.
        uint32_t outer = current_line();
        uint32_t inner = 0;
        for (size_t i = 0; b && i < b->head; i++) inner += b->buffer[i] == '\n';
        base = outer > inner + 1 ? outer - 1 - inner : 0;
        index = g_position.file;
    } else {
        index = file_index(file);
    }
    g_position = (TokenPosition){ .buffer = b, .line = base, .file = index };
    return previous;
}

void token_position_end(TokenPosition previous) {
    g_position = previous;
}

KValue token_new(int kind, KValue value) {
    interpreter_types_init();
    Token* t;
    KValue v = arena_alloc(TYPE_TOKEN, (void**)&t);
    if (kv_is_null(v)) return KV_NULL;
    t->kind = kind;
    dc_retain(value);
    t->value = value;
    t->line = current_line();
    t->file = g_position.buffer ? g_position.file : 0;
    return v;
}

KValue token_at_position(KValue tok) {
    return token_new(token_kind(tok), token_value(tok));
}

KValue token_like(KValue where, int kind, KValue value) {
    KValue v = token_new(kind, value);
    Token* t = kv_type(v) == TYPE_TOKEN ? (Token*)arena_get(v) : NULL;
    if (t) {
        t->line = token_line(where);
        t->file = token_file(where);
    }
    return v;
}

static inline Token* token_ptr(KValue tok) {
    return kv_type(tok) == TYPE_TOKEN ? (Token*)arena_get(tok) : NULL;
}

int token_kind(KValue tok) {
    Token* t = token_ptr(tok);
    return t ? t->kind : 0;
}

KValue token_value(KValue tok) {
    Token* t = token_ptr(tok);
    return t ? t->value : KV_NULL;
}

uint32_t token_line(KValue tok) {
    Token* t = token_ptr(tok);
    return t ? t->line : 0;
}

uint16_t token_file(KValue tok) {
    Token* t = token_ptr(tok);
    return t ? t->file : 0;
}

const char* token_text(KValue tok) {
    KValue v = token_value(tok);
    return dc_is_string(v) ? dc_string_chars(v) : "";
}

static KValue block_new(BlockType type, const char* releases) {
    interpreter_types_init();
    Block* b;
    KValue v = arena_alloc(TYPE_BLOCK, (void**)&b);
    if (kv_is_null(v)) return KV_NULL;
    b->typeB = type;
    b->releases = releases;
    return v;
}

const Block* block_get(KValue v) {
    return kv_type(v) == TYPE_BLOCK ? (const Block*)arena_get(v) : NULL;
}

// Inserta clave -> valor y suelta la referencia del creador.
static void put_owned(KValue table, const char* key, KValue value) {
    int kind = token_kind(value);
    if (kind && kv_is_null(token_value(value)) && g_tables.spelling_count < SPELLINGS_MAX && strlen(key) < 16) {
        g_tables.spellings[g_tables.spelling_count].kind = kind;
        snprintf(g_tables.spellings[g_tables.spelling_count++].text, 16, "%s", key);
    }
    dc_dict_put(table, key, value);
    dc_release(value);
}
// Una palabra que es otro nombre de un operador: su token lleva el texto.
static void put_word(const char* word, int kind) {
    KValue text = dc_string_new(word);
    put_owned(g_tables.keywords, word, token_new(kind, text));
    dc_release(text);
}

// ==================== INICIALIZACIÓN DE TABLA HASH ====================

bool token_tables_init(void) {
    if (!kv_is_null(g_tables.symbols)) return true;
    interpreter_types_init();
    g_tables.symbols = dc_table_new(128);
    g_tables.keywords = dc_table_new(64);
    if (kv_is_null(g_tables.symbols) || kv_is_null(g_tables.keywords)) {
        fprintf(stderr, "❌ Error: not enough memory to compile\n");
        return false;
    }

    // Tokens de un solo carácter
    put_owned(g_tables.symbols, ",", token_new(TOKEN_COMMA, KV_NULL));
    put_owned(g_tables.symbols, ".", token_new(TOKEN_DOT, KV_NULL));
    put_owned(g_tables.symbols, ":", token_new(TOKEN_COLON, KV_NULL));
    put_owned(g_tables.symbols, ";", token_new(TOKEN_SEMICOLON, KV_NULL));
    put_owned(g_tables.symbols, "(", token_new(TOKEN_LEFT_PAREN, KV_NULL));
    put_owned(g_tables.symbols, ")", token_new(TOKEN_RIGHT_PAREN, KV_NULL));
    put_owned(g_tables.symbols, "+", token_new(TOKEN_PLUS, KV_NULL));
    put_owned(g_tables.symbols, "-", token_new(TOKEN_MINUS, KV_NULL));
    put_owned(g_tables.symbols, "*", token_new(TOKEN_STAR, KV_NULL));
    put_owned(g_tables.symbols, "/", token_new(TOKEN_SLASH, KV_NULL));
    put_owned(g_tables.symbols, "%", token_new(TOKEN_PERCENT, KV_NULL));
    put_owned(g_tables.symbols, "[", token_new(TOKEN_LEFT_BRACKET, KV_NULL));
    put_owned(g_tables.symbols, "]", token_new(TOKEN_RIGHT_BRACKET, KV_NULL));
    put_owned(g_tables.symbols, "{", token_new(TOKEN_LEFT_BRACE, KV_NULL));
    put_owned(g_tables.symbols, "}", token_new(TOKEN_RIGHT_BRACE, KV_NULL));
    put_owned(g_tables.symbols, "<", token_new(TOKEN_LESS, KV_NULL));
    put_owned(g_tables.symbols, ">", token_new(TOKEN_GREATER, KV_NULL));
    put_owned(g_tables.symbols, "=", token_new(TOKEN_ASSIGN, KV_NULL));
    put_owned(g_tables.symbols, "!", token_new(TOKEN_BANG, KV_NULL));
    put_owned(g_tables.symbols, "?", token_new(TOKEN_QUESTION, KV_NULL));
    
    // Tokens de dos caracteres
    put_owned(g_tables.symbols, "**", token_new(TOKEN_CARET, KV_NULL));
    put_owned(g_tables.symbols, "<=", token_new(TOKEN_LESS_EQUAL, KV_NULL));
    put_owned(g_tables.symbols, ">=", token_new(TOKEN_GREATER_EQUAL, KV_NULL));
    put_owned(g_tables.symbols, "&&", token_new(TOKEN_AND, KV_NULL));
    put_owned(g_tables.symbols, "||", token_new(TOKEN_OR, KV_NULL));
    put_owned(g_tables.symbols, "==", token_new(TOKEN_EQUAL_EQUAL, KV_NULL));
    put_owned(g_tables.symbols, "!=", token_new(TOKEN_BANG_EQUAL, KV_NULL));
    put_owned(g_tables.symbols, "+=", token_new(TOKEN_PLUS_ASSIGN, KV_NULL));
    put_owned(g_tables.symbols, "-=", token_new(TOKEN_MINUS_ASSIGN, KV_NULL));
    put_owned(g_tables.symbols, "*=", token_new(TOKEN_STAR_ASSIGN, KV_NULL));
    put_owned(g_tables.symbols, "/=", token_new(TOKEN_SLASH_ASSIGN, KV_NULL));
    put_owned(g_tables.symbols, "%=", token_new(TOKEN_PERCENT_ASSIGN, KV_NULL));
    put_owned(g_tables.symbols, "=>", token_new(TOKEN_ARROW, KV_NULL));
    put_owned(g_tables.symbols, "?.", token_new(TOKEN_OPTIONAL_DOT, KV_NULL));
    put_owned(g_tables.symbols, "++", token_new(TOKEN_PLUS_PLUS, KV_NULL));
    put_owned(g_tables.symbols, "--", token_new(TOKEN_MINUS_MINUS, KV_NULL));
    put_owned(g_tables.symbols, "??", token_new(TOKEN_COALESCE, KV_NULL));

    // De tres: == ya compara sin convertir tipos, así que === es lo mismo.
    put_owned(g_tables.symbols, "...", token_new(TOKEN_ELLIPSIS, KV_NULL));
    put_owned(g_tables.symbols, "===", token_new(TOKEN_EQUAL_EQUAL, KV_NULL));
    put_owned(g_tables.symbols, "!==", token_new(TOKEN_BANG_EQUAL, KV_NULL));
    
    // Bloques de comentarios
    put_owned(g_tables.symbols, "/*", block_new(COMMENT_BLOCK, "*/"));
    put_owned(g_tables.symbols, "//", block_new(COMMENT_BLOCK, "\n"));
    put_owned(g_tables.symbols, "#", block_new(COMMENT_BLOCK, "\n"));
    put_owned(g_tables.symbols, "`", block_new(TEMPLATE_BLOCK, "`"));   // `texto ${valor}`
    
    // Bloques de strings
    put_owned(g_tables.symbols, "'", block_new(STRING_BLOCK, "'"));
    put_owned(g_tables.symbols, "\"", block_new(STRING_BLOCK, "\""));
    put_owned(g_tables.symbols, "''", token_new(TOKEN_STRING, dc_string_new("")));
    put_owned(g_tables.symbols, "\"\"", token_new(TOKEN_STRING, dc_string_new("")));
    
    // Bloques especiales
    put_owned(g_tables.symbols, "#!", block_new(MENTION_BLOCK, "\n"));
    put_owned(g_tables.symbols, "!#", block_new(MENTION_BLOCK, "\n"));
    put_owned(g_tables.symbols, "<!--", block_new(COMMENT_BLOCK, "-->"));
    
    // ==================== PALABRAS CLAVE ====================
    // Palabras clave de control de flujo
    put_owned(g_tables.keywords, "if", token_new(TOKEN_IF, KV_NULL));
    put_owned(g_tables.keywords, "else", token_new(TOKEN_ELSE, KV_NULL));
    put_owned(g_tables.keywords, "while", token_new(TOKEN_WHILE, KV_NULL));
    put_owned(g_tables.keywords, "for", token_new(TOKEN_FOR, KV_NULL));
    put_owned(g_tables.keywords, "return", token_new(TOKEN_RETURN, KV_NULL));
    put_owned(g_tables.keywords, "break", token_new(TOKEN_BREAK, KV_NULL));
    put_owned(g_tables.keywords, "continue", token_new(TOKEN_CONTINUE, KV_NULL));
    // switch y case no son reservadas: Sugar.c las marca donde toca.
    put_owned(g_tables.keywords, "default", token_new(TOKEN_DEFAULT, KV_NULL));
    
    // Palabras clave de valores literales
    put_owned(g_tables.keywords, "null",  token_new(TOKEN_NULL, KV_NULL));
    put_owned(g_tables.keywords, "true",  token_new(TOKEN_TRUE, KV_TRUE));
    put_owned(g_tables.keywords, "false", token_new(TOKEN_FALSE, KV_FALSE));
    put_owned(g_tables.keywords, "undefined", token_new(TOKEN_UNDEFINED, KV_NULL));
    
    // Palabras clave de declaración
    put_owned(g_tables.keywords, "var", token_new(TOKEN_VAR, KV_NULL));
    put_owned(g_tables.keywords, "let", token_new(TOKEN_LET, KV_NULL));
    put_owned(g_tables.keywords, "const", token_new(TOKEN_CONST, KV_NULL));
    put_owned(g_tables.keywords, "function", token_new(TOKEN_FUNCTION, KV_NULL));
    put_owned(g_tables.keywords, "class", token_new(TOKEN_CLASS, KV_NULL));
    
    // Palabras clave de operadores lógicos, con su texto (Sugar.c: {or: 1})
    put_word("and", TOKEN_AND);
    put_word("or", TOKEN_OR);
    put_word("not", TOKEN_BANG);
    
    // Palabras clave adicionales
    
    put_owned(g_tables.keywords, "new", token_new(TOKEN_NEW, KV_NULL));
    put_owned(g_tables.keywords, "this", token_new(TOKEN_THIS, KV_NULL));

    put_owned(g_tables.keywords, "in", token_new(TOKEN_IN, KV_NULL));
    put_owned(g_tables.keywords, "await", token_new(TOKEN_AWAIT, KV_NULL));

    return true;
}

// ==================== BÚSQUEDA RÁPIDA DE TOKENS ====================

/**
 * Busca un token/bloque por su representación en string
 * Intenta buscar tokens de 4, 3, 2 y 1 caracteres en ese orden
 * @param symbol_str Cadena de entrada con el símbolo
 * @param consumed Puntero donde se almacena cuántos caracteres se consumieron
 * @return Token/Bloque encontrado o NULL si no existe
 */
KValue token_search(const char* symbol_str, int* consumed) {
    *consumed = 1; // Por defecto, consumimos 1 carácter

    // Intentar primero con 4 caracteres (<!--)
    if (symbol_str[0] && symbol_str[1] && symbol_str[2] && symbol_str[3]) {
        char temp_buffer_4[5] = {symbol_str[0], symbol_str[1], symbol_str[2], symbol_str[3], '\0'};
        KValue token_result = dc_dict_get(g_tables.symbols, temp_buffer_4);
        if (!kv_is_null(token_result)) {
            *consumed = 4;
            return token_result;
        }
    }

    // Con 3 (..., ===, !==)
    if (symbol_str[0] && symbol_str[1] && symbol_str[2]) {
        char temp_buffer_3[4] = {symbol_str[0], symbol_str[1], symbol_str[2], '\0'};
        KValue token_result = dc_dict_get(g_tables.symbols, temp_buffer_3);
        if (!kv_is_null(token_result)) {
            *consumed = 3;
            return token_result;
        }
    }

    // Intentar con 2 caracteres
    if (symbol_str[0] && symbol_str[1]) {
        char temp_buffer_2[3] = {symbol_str[0], symbol_str[1], '\0'};
        KValue token_result = dc_dict_get(g_tables.symbols, temp_buffer_2);
        if (!kv_is_null(token_result)) {
            *consumed = 2;
            return token_result;
        }
    }

    // Intentar con 1 carácter
    if (symbol_str[0]) {
        char temp_buffer_1[2] = {symbol_str[0], '\0'};
        KValue token_result = dc_dict_get(g_tables.symbols, temp_buffer_1);
        if (!kv_is_null(token_result)) {
            *consumed = 1;
            return token_result;
        }
    }
    return KV_NULL;
}

// ==================== BÚSQUEDA RÁPIDA DE PALABRAS CLAVE ====================

/**
 * Busca si un identificador es una palabra clave
 * Retorna el token correspondiente o NULL si no es palabra clave
 * @param identifier Identificador a buscar
 * @return Token de palabra clave o NULL
 */
KValue keyword_search(const char* identifier) {
    if (!identifier || kv_is_null(g_tables.keywords)) return KV_NULL;
    
    // Búsqueda O(1) en tabla hash
    KValue keyword_result = dc_dict_get(g_tables.keywords, identifier);
    return keyword_result;
}
// ==================== MENSAJES CON SITIO ====================

const char* token_spelling(KValue tok, char* out, size_t size) {
    KValue v = token_value(tok);
    int kind = token_kind(tok);
    if (dc_is_string(v)) {
        if (kind == TOKEN_STRING) snprintf(out, size, "\"%.40s%s\"", dc_string_chars(v), strlen(dc_string_chars(v)) > 40 ? "..." : "");
        else snprintf(out, size, "'%.40s'", dc_string_chars(v));
        return out;
    }
    if (kv_is_number(v)) {
        snprintf(out, size, "'%g'", kv_to_number(v));
        return out;
    }
    for (int i = 0; i < g_tables.spelling_count; i++)
        if (g_tables.spellings[i].kind == kind) {
            snprintf(out, size, "'%s'", g_tables.spellings[i].text);
            return out;
        }
    if (kind == TOKEN_EOF || kind == 0) snprintf(out, size, "the end of the file");
    else snprintf(out, size, "this token");
    return out;
}

KValue token_here(void) { return g_report.here; }

void token_report_here(KValue tok) {
    if (kv_type(tok) != TYPE_TOKEN) tok = KV_NULL;
    dc_retain(tok);
    dc_release(g_report.here);
    g_report.here = tok;
}

// La ruta relativa a la carpeta actual si está dentro (más corta y se puede abrir).
static const char* display_path(const char* file, char* out, size_t size) {
    char cwd[PATH_MAX];
    size_t n;
    if (file[0] == '/' && getcwd(cwd, sizeof cwd) && (n = strlen(cwd)) > 1 &&
        strncmp(file, cwd, n) == 0 && file[n] == '/') {
        snprintf(out, size, "%s", file + n + 1);
        return out;
    }
    return file;
}

const char* token_where(KValue tok, char* out, size_t size) {
    if (kv_is_null(tok)) tok = g_report.here;
    uint32_t line = token_line(tok);
    const char* file = token_file_name(token_file(tok));
    out[0] = '\0';
    if (line == 0 || !file || !file[0]) return out;
    // La shell compila cada entrada como un shell.pz que no existe: sin sitio.
    if (file[0] == '/' && access(file, F_OK) != 0) return out;
    char shown[PATH_MAX];
    snprintf(out, size, "%s:%u: ", display_path(file, shown, sizeof shown), line);
    return out;
}

// La línea `line` del archivo (sin el salto). false si no se puede leer.
static bool source_line(const char* file, uint32_t line, char* out, size_t size) {
    FILE* f = fopen(file, "r");
    if (!f) return false;
    uint32_t current = 1;
    int c;
    size_t n = 0;
    while (current < line && (c = fgetc(f)) != EOF)
        if (c == '\n') current++;
    while (current == line && (c = fgetc(f)) != EOF && c != '\n') {
        if (n + 1 < size) out[n++] = c == '\t' ? ' ' : (char)c;
    }
    fclose(f);
    out[n] = '\0';
    if (current != line) return false;
    // Sin espacios al final; las líneas vacías no se muestran.
    while (n > 0 && isspace((unsigned char)out[n - 1])) out[--n] = '\0';
    return n > 0;
}

size_t token_report_warnings(void) { return g_report.warnings; }

void token_report(KValue tok, TokenReport kind, const char* fmt, ...) {
    if (kind == TOKEN_REPORT_WARNING) g_report.warnings++;
    if (kv_is_null(tok)) tok = g_report.here;
    char where[PATH_MAX + 32];
    token_where(tok, where, sizeof where);
    char message[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    // La primera línea es el mensaje; las demás (pistas) van tras el código.
    size_t len = strlen(message);
    bool newline = len > 0 && message[len - 1] == '\n';
    if (newline) message[--len] = '\0';
    char* rest = strchr(message, '\n');
    if (rest) *rest++ = '\0';
    fprintf(stderr, "%s%s%s\n", kind == TOKEN_REPORT_ERROR ? "❌ " : "⚠️  ", where, message);
    const char* file = token_file_name(token_file(tok));
    uint32_t line = token_line(tok);
    char text[512];
    if (where[0] && file && source_line(file, line, text, sizeof text))
        fprintf(stderr, "   %4u | %s\n", line, text);
    if (rest) fprintf(stderr, "%s%s", rest, newline ? "\n" : "");
}
