#include "utils/json.h"
#include "utils/string_utils.h"
#include "utils/num_cast.h"
#include "VMInstruction.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

// ============================================================================
// JsonBuf
// ============================================================================

void json_buf_init(JsonBuf* b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void json_buf_free(JsonBuf* b) {
    free(b->data);
    json_buf_init(b);
}

char* json_buf_take(JsonBuf* b) {
    char* data = b->data;
    if (!data) data = calloc(1, 1);
    json_buf_init(b);
    return data;
}

static bool json_buf_reserve(JsonBuf* b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 64;
    while (b->len + extra + 1 > cap) cap *= 2;
    char* data = realloc(b->data, cap);
    if (!data) return false;
    b->data = data;
    b->cap = cap;
    return true;
}

void json_buf_put(JsonBuf* b, const char* text, size_t len) {
    if (!json_buf_reserve(b, len)) return;
    memcpy(b->data + b->len, text, len);
    b->len += len;
    b->data[b->len] = '\0';
}

void json_buf_puts(JsonBuf* b, const char* text) {
    json_buf_put(b, text, strlen(text));
}

void json_buf_printf(JsonBuf* b, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n > 0 && json_buf_reserve(b, (size_t)n)) {
        vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
        b->len += (size_t)n;
    }
    va_end(ap);
}

// ============================================================================
// Escritura
// ============================================================================

static void json_put_string_len(JsonBuf* b, const char* text, size_t len) {
    json_buf_put(b, "\"", 1);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        switch (c) {
            case '"':  json_buf_put(b, "\\\"", 2); break;
            case '\\': json_buf_put(b, "\\\\", 2); break;
            case '\n': json_buf_put(b, "\\n", 2); break;
            case '\r': json_buf_put(b, "\\r", 2); break;
            case '\t': json_buf_put(b, "\\t", 2); break;
            default:
                if (c < 0x20 || c == 0x7f) json_buf_printf(b, "\\u%04x", c);
                else json_buf_put(b, (const char*)&text[i], 1);
        }
    }
    json_buf_put(b, "\"", 1);
}

void json_put_string(JsonBuf* b, const char* text) {
    if (!text) {
        json_buf_puts(b, "null");
        return;
    }
    json_put_string_len(b, text, strlen(text));
}

static void json_number_text(double n, char* out, size_t size) {
    if (!isfinite(n)) {      // JSON no tiene NaN ni Infinity
        snprintf(out, size, "null");
        return;
    }
    kv_number_text(n, out, size);
}

void json_put_number(JsonBuf* b, double n) {
    char text[KV_NUMBER_TEXT_MAX];
    json_number_text(n, text, sizeof text);
    json_buf_puts(b, text);
}

typedef struct {
    JsonBuf* b;
    bool first;
    int depth;
} WriteCtx;

static void json_write_depth(JsonBuf* b, KValue v, int depth);

static bool write_entry(const char* key, KValue value, void* ud) {
    WriteCtx* w = ud;
    if (!w->first) json_buf_put(w->b, ",", 1);
    w->first = false;
    json_put_string(w->b, key);
    json_buf_put(w->b, ":", 1);
    json_write_depth(w->b, value, w->depth);
    return true;
}

static void json_write_depth(JsonBuf* b, KValue v, int depth) {
    if (depth > 64) {
        json_buf_puts(b, "null");
        return;
    }
    if (kv_is_null(v)) json_buf_puts(b, "null");
    else if (kv_is_true(v)) json_buf_puts(b, "true");
    else if (kv_is_false(v)) json_buf_puts(b, "false");
    else if (kv_is_int(v)) json_buf_printf(b, "%lld", (long long)kv_to_int64(v));
    else if (kv_is_number(v)) json_put_number(b, kv_to_number(v));
    else if (dc_is_string(v)) json_put_string_len(b, dc_string_chars(v), dc_string_len(v));
    else if (dc_is_array(v)) {
        json_buf_put(b, "[", 1);
        uint32_t n = dc_array_len(v);
        for (uint32_t i = 0; i < n; i++) {
            if (i) json_buf_put(b, ",", 1);
            json_write_depth(b, dc_array_get(v, i), depth + 1);
        }
        json_buf_put(b, "]", 1);
#ifndef KINTSUGI_WITHOUT_VM   // kintsugi-installer no lleva la VM: no hay closures
    } else if (vm_is_closure(v)) {
        json_buf_puts(b, "null");   // un closure: como cualquier función, sin lo que captura
#endif
    } else if (dc_is_dict(v)) {
        WriteCtx w = { b, true, depth + 1 };
        json_buf_put(b, "{", 1);
        dc_dict_foreach(v, write_entry, &w);
        json_buf_put(b, "}", 1);
    } else {
        json_buf_puts(b, "null");
    }
}

void json_write(JsonBuf* b, KValue v) {
    json_write_depth(b, v, 0);
}

// ============================================================================
// Lectura
// ============================================================================

typedef struct {
    const char* p;
    const char* end;
    char* err;
    size_t err_size;
    bool failed;
    bool in_text;   // entre comillas: ahí / y # no son comentarios
} Parser;

static void fail(Parser* ps, const char* msg) {
    if (ps->failed) return;
    if (!ps->in_text && ps->p < ps->end && (*ps->p == '/' || *ps->p == '#')) msg = "JSON has no comments";
    ps->failed = true;
    if (ps->err && ps->err_size) snprintf(ps->err, ps->err_size, "%s", msg);
}

static void skip_ws(Parser* ps) {
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r'))
        ps->p++;
}

static bool literal(Parser* ps, const char* word) {
    size_t n = strlen(word);
    if ((size_t)(ps->end - ps->p) >= n && memcmp(ps->p, word, n) == 0) {
        ps->p += n;
        return true;
    }
    return false;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_hex4(Parser* ps, unsigned* out) {
    if (ps->end - ps->p < 4) return false;
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_value(ps->p[i]);
        if (h < 0) return false;
        v = v * 16 + (unsigned)h;
    }
    ps->p += 4;
    *out = v;
    return true;
}

static void put_utf8(JsonBuf* b, unsigned cp) {
    char out[4];
    size_t n;
    if (cp < 0x80) { out[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    } else {
        out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
    }
    json_buf_put(b, out, n);
}

// Lee un texto entre comillas (ps->p apunta a la comilla de apertura).
static bool parse_string_raw(Parser* ps, JsonBuf* out) {
    ps->p++;
    ps->in_text = true;
    while (ps->p < ps->end) {
        char c = *ps->p++;
        if (c == '"') { ps->in_text = false; return true; }
        if ((unsigned char)c < 0x20) {
            fail(ps, "control character inside a string");
            return false;
        }
        if (c != '\\') {
            json_buf_put(out, &c, 1);
            continue;
        }
        if (ps->p >= ps->end) break;
        char e = *ps->p++;
        switch (e) {
            case '"': json_buf_put(out, "\"", 1); break;
            case '\\': json_buf_put(out, "\\", 1); break;
            case '/': json_buf_put(out, "/", 1); break;
            case 'b': json_buf_put(out, "\b", 1); break;
            case 'f': json_buf_put(out, "\f", 1); break;
            case 'n': json_buf_put(out, "\n", 1); break;
            case 'r': json_buf_put(out, "\r", 1); break;
            case 't': json_buf_put(out, "\t", 1); break;
            case 'u': {
                unsigned cp;
                if (!read_hex4(ps, &cp)) { fail(ps, "malformed \\u escape"); return false; }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    unsigned low;
                    if (ps->end - ps->p >= 6 && ps->p[0] == '\\' && ps->p[1] == 'u') {
                        ps->p += 2;
                        if (!read_hex4(ps, &low) || low < 0xDC00 || low > 0xDFFF) {
                            fail(ps, "malformed surrogate pair");
                            return false;
                        }
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    } else {
                        cp = 0xFFFD;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    cp = 0xFFFD;
                }
                put_utf8(out, cp);
                break;
            }
            default:
                fail(ps, "unknown escape");
                return false;
        }
    }
    fail(ps, "unterminated string");
    return false;
}

static KValue parse_value(Parser* ps, int depth);

static KValue parse_number(Parser* ps) {
    const char* start = ps->p;
    bool is_float = false;
    if (ps->p < ps->end && *ps->p == '-') ps->p++;
    if (ps->p >= ps->end || !(*ps->p >= '0' && *ps->p <= '9')) {
        fail(ps, "malformed number");
        return KV_NULL;
    }
    while (ps->p < ps->end) {
        char c = *ps->p;
        if (c >= '0' && c <= '9') ps->p++;
        else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') { is_float = true; ps->p++; }
        else break;
    }
    char text[64];
    size_t n = (size_t)(ps->p - start);
    if (n >= sizeof text) {
        fail(ps, "number too long");
        return KV_NULL;
    }
    memcpy(text, start, n);
    text[n] = '\0';
    char* endp;
    if (!is_float) {
        long long v = strtoll(text, &endp, 10);
        if (*endp == '\0' && v > -9007199254740992LL && v < 9007199254740992LL) return kv_int(v);
    }
    double d = strtod(text, &endp);
    if (*endp != '\0') {
        fail(ps, "malformed number");
        return KV_NULL;
    }
    // El rango antes de convertir: (int64_t)1e999 es UB.
    if (kv_num_is_safe_int(d)) return kv_int((int64_t)d);
    return kv_double(d);
}

// [1, 2,] y {"a": 1,}: en otros lenguajes vale; aquí se dice qué sobra.
static bool extra_comma(Parser* ps, bool comma, char close) {
    if (!comma || ps->p >= ps->end || *ps->p != close) return false;
    fail(ps, close == '}' ? "extra comma before '}'" : "extra comma before ']'");
    return true;
}

static KValue parse_value(Parser* ps, int depth) {
    if (depth > 64) {
        fail(ps, "too deeply nested");
        return KV_NULL;
    }
    skip_ws(ps);
    if (ps->p >= ps->end) {
        fail(ps, "missing value");
        return KV_NULL;
    }
    char c = *ps->p;
    if (c == '"') {
        JsonBuf s;
        json_buf_init(&s);
        KValue v = KV_NULL;
        if (parse_string_raw(ps, &s)) v = dc_string_new_len(s.data ? s.data : "", s.len);
        json_buf_free(&s);
        return v;
    }
    if (c == '{') {
        ps->p++;
        KValue obj = dc_tree_new();
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == '}') { ps->p++; return obj; }
        bool comma = false;
        while (!ps->failed) {
            skip_ws(ps);
            if (extra_comma(ps, comma, '}')) break;
            if (ps->p >= ps->end || *ps->p != '"') { fail(ps, "expected a key"); break; }
            JsonBuf key;
            json_buf_init(&key);
            if (!parse_string_raw(ps, &key)) { json_buf_free(&key); break; }
            skip_ws(ps);
            if (ps->p >= ps->end || *ps->p != ':') { fail(ps, "expected ':'"); json_buf_free(&key); break; }
            ps->p++;
            KValue value = parse_value(ps, depth + 1);
            if (!ps->failed) dc_dict_put(obj, key.data ? key.data : "", value);
            dc_release(value);
            json_buf_free(&key);
            skip_ws(ps);
            if (ps->p < ps->end && *ps->p == ',') { ps->p++; comma = true; continue; }
            if (ps->p < ps->end && *ps->p == '}') { ps->p++; break; }
            fail(ps, "expected ',' or '}'");
        }
        if (ps->failed) { dc_release(obj); return KV_NULL; }
        return obj;
    }
    if (c == '[') {
        ps->p++;
        KValue arr = dc_array_new(4);
        skip_ws(ps);
        if (ps->p < ps->end && *ps->p == ']') { ps->p++; return arr; }
        bool comma = false;
        while (!ps->failed) {
            skip_ws(ps);
            if (extra_comma(ps, comma, ']')) break;
            KValue value = parse_value(ps, depth + 1);
            if (!ps->failed) dc_array_push(arr, value);
            dc_release(value);
            skip_ws(ps);
            if (ps->p < ps->end && *ps->p == ',') { ps->p++; comma = true; continue; }
            if (ps->p < ps->end && *ps->p == ']') { ps->p++; break; }
            fail(ps, "expected ',' or ']'");
        }
        if (ps->failed) { dc_release(arr); return KV_NULL; }
        return arr;
    }
    if (literal(ps, "true")) return KV_TRUE;
    if (literal(ps, "false")) return KV_FALSE;
    if (literal(ps, "null")) return KV_NULL;
    if (c == '-' || (c >= '0' && c <= '9')) return parse_number(ps);
    fail(ps, "invalid value");
    return KV_NULL;
}

bool json_parse(const char* text, size_t len, KValue* out, char* err, size_t err_size) {
    return json_parse_line(text, len, out, err, err_size, NULL);
}

bool json_parse_line(const char* text, size_t len, KValue* out, char* err, size_t err_size, unsigned* line) {
    *out = KV_NULL;
    if (line) *line = 1;
    if (err && err_size) err[0] = '\0';
    if (!text) {
        if (err && err_size) snprintf(err, err_size, "empty text");
        return false;
    }
    Parser ps = { .p = text, .end = text + len, .err = err, .err_size = err_size };
    KValue v = parse_value(&ps, 0);
    skip_ws(&ps);
    if (!ps.failed && ps.p != ps.end) fail(&ps, "extra text after the value");
    if (ps.failed) {
        for (const char* p = text; line && p < ps.p; p++) *line += *p == '\n';
        dc_release(v);
        return false;
    }
    *out = v;
    return true;
}

const char* json_get_string(KValue obj, const char* key) {
    if (!dc_is_dict(obj)) return NULL;
    KValue v = dc_dict_get(obj, key);
    return dc_is_string(v) ? dc_string_chars(v) : NULL;
}

bool json_get_int(KValue obj, const char* key, int64_t* out) {
    if (!dc_is_dict(obj)) return false;
    KValue v = dc_dict_get(obj, key);
    if (!kv_is_number(v)) return false;
    *out = kv_to_int64(v);
    return true;
}
