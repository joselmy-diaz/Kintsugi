#define _GNU_SOURCE   // memmem
/**
 * @file methods.c
 * @brief Métodos de arreglos, textos y números (OP_CALL_METHOD).
 *
 * a.map(f), a.filter(f), s.split(","), n.toFixed(2)... con los nombres de
 * JavaScript. Las funciones que reciben (f) se llaman con (elemento, índice)
 * mediante vm_call, así que valen funciones del programa, closures y nativas.
 * Los textos se cuentan por caracteres UTF-8, igual que for-in.
 */

#include "VMInstruction.h"
#include "utils/string_utils.h"
#include "utils/num_cast.h"
#include "utf8.h"
#include "logging.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- ayudas

static KValue arg_at(const KValue* args, size_t argc, size_t i) {
    return i < argc ? args[i] : KV_NULL;
}

// Llama a f(elemento, índice). Referencia nueva.
static KValue call_item(VM* vm, KValue f, KValue item, uint32_t index) {
    KValue call_args[2] = { item, kv_int(index) };
    return vm_call(vm, f, call_args, 2);
}

static bool need_function(const char* method, KValue f) {
    if (vm_is_callable(f)) return true;
    SCRIPT_ERROR("%s: the argument must be a function", method);
    return false;
}

// Texto de un valor para join: como al concatenar, pero null queda vacío.
static void append_text(KValue out, KValue v) {
    if (dc_is_string(v)) { dc_string_append(out, dc_string_chars(v), dc_string_len(v)); return; }
    if (kv_is_null(v)) return;
    char buffer[KV_NUMBER_TEXT_MAX];
    vm_concat_text(v, buffer, sizeof buffer);
    dc_string_append(out, buffer, strlen(buffer));
}

// Índice estilo slice: negativo cuenta desde el final; recortado a [0, len].
static int64_t clamp_index(KValue v, int64_t len, int64_t fallback) {
    if (!kv_is_number(v)) return fallback;
    int64_t i = kv_to_int64(v);   // satura: a.slice(1e300) no es UB
    if (i < 0) i += len;
    if (i < 0) i = 0;
    if (i > len) i = len;
    return i;
}

// Orden por defecto de sort: números de menor a mayor, textos por bytes; los
// números van antes que los textos y el resto al final.
static int default_compare(KValue a, KValue b) {
    int ra = kv_is_number(a) ? 0 : dc_is_string(a) ? 1 : 2;
    int rb = kv_is_number(b) ? 0 : dc_is_string(b) ? 1 : 2;
    if (ra != rb) return ra - rb;
    if (ra == 0) {
        double x = kv_to_number(a), y = kv_to_number(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    if (ra == 1) return vm_string_compare(a, b);
    return 0;
}

typedef struct { VM* vm; KValue f; } SortCtx;

static int compare(const SortCtx* ctx, KValue a, KValue b) {
    if (kv_is_null(ctx->f)) return default_compare(a, b);
    KValue pair[2] = { a, b };
    KValue r = vm_call(ctx->vm, ctx->f, pair, 2);
    double d = kv_is_number(r) ? kv_to_number(r) : 0;
    dc_release(r);
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

// Mezcla estable (como sort de JavaScript); items y tmp tienen n elementos.
static void merge_sort(const SortCtx* ctx, KValue* items, KValue* tmp, size_t n) {
    if (n < 2) return;
    size_t mid = n / 2;
    merge_sort(ctx, items, tmp, mid);
    merge_sort(ctx, items + mid, tmp, n - mid);
    size_t i = 0, j = mid, k = 0;
    while (i < mid && j < n) tmp[k++] = compare(ctx, items[j], items[i]) < 0 ? items[j++] : items[i++];
    while (i < mid) tmp[k++] = items[i++];
    while (j < n) tmp[k++] = items[j++];
    memcpy(items, tmp, n * sizeof *items);
}

// [clave, valor], para entries() y for (k, v in o). Se queda con las dos.
static void push_pair(KValue out, KValue key, KValue value) {
    KValue pair = dc_array_new(2);
    dc_array_push(pair, key);
    dc_array_push(pair, value);
    dc_array_push(out, pair);
    dc_release(pair);
    dc_release(key);
    dc_release(value);
}

// El compilador llama a $entries (for (k, v in x)) y $has (k in x): con $ no
// chocan con un campo del objeto.
static bool is_entries(const char* name) { return strcmp(name[0] == '$' ? name + 1 : name, "entries") == 0; }
static bool is_has(const char* name) { return strcmp(name[0] == '$' ? name + 1 : name, "has") == 0; }

// ---------------------------------------------------------------- arreglos

static bool array_method(VM* vm, KValue a, const char* name, const KValue* args, size_t argc,
                         KValue* result) {
    KValue f = arg_at(args, argc, 0);
    // Los recorridos llegan hasta aquí: lo que la función añada no se recorre.
    uint32_t len = dc_array_len(a);

    if (strcmp(name, "push") == 0) {
        for (size_t i = 0; i < argc; i++)
            if (!dc_array_push(a, args[i])) { SCRIPT_ERROR("push: not enough memory"); break; }
        *result = kv_int(dc_array_len(a));
    } else if (strcmp(name, "pop") == 0) {
        *result = len ? dc_array_pop(a) : KV_NULL;
    } else if (strcmp(name, "shift") == 0) {
        *result = len ? dc_array_remove(a, 0) : KV_NULL;
    } else if (strcmp(name, "unshift") == 0) {
        for (size_t i = argc; i > 0; i--) dc_array_insert_at(a, 0, args[i - 1]);
        *result = kv_int(dc_array_len(a));
    } else if (strcmp(name, "map") == 0) {
        if (!need_function("map", f)) return true;
        KValue out = dc_array_new(len);
        for (uint32_t i = 0; i < len && i < dc_array_len(a); i++) {
            KValue item = dc_array_get(a, i);
            dc_retain(item);
            KValue r = call_item(vm, f, item, i);
            dc_release(item);
            dc_array_push(out, r);
            dc_release(r);
        }
        *result = out;
    } else if (strcmp(name, "filter") == 0) {
        if (!need_function("filter", f)) return true;
        KValue out = dc_array_new(len);
        for (uint32_t i = 0; i < len && i < dc_array_len(a); i++) {
            KValue item = dc_array_get(a, i);
            dc_retain(item);
            KValue r = call_item(vm, f, item, i);
            if (vm_truthy(r)) dc_array_push(out, item);
            dc_release(r);
            dc_release(item);
        }
        *result = out;
    } else if (strcmp(name, "forEach") == 0) {
        if (!need_function("forEach", f)) return true;
        for (uint32_t i = 0; i < len && i < dc_array_len(a); i++) {
            KValue item = dc_array_get(a, i);
            dc_retain(item);
            dc_release(call_item(vm, f, item, i));
            dc_release(item);
        }
    } else if (strcmp(name, "find") == 0 || strcmp(name, "findIndex") == 0 ||
               strcmp(name, "some") == 0 || strcmp(name, "every") == 0) {
        if (!need_function(name, f)) return true;
        bool every = name[0] == 'e';
        int64_t hit = -1;
        for (uint32_t i = 0; i < len && i < dc_array_len(a) && hit < 0; i++) {
            KValue item = dc_array_get(a, i);
            dc_retain(item);
            KValue r = call_item(vm, f, item, i);
            if (vm_truthy(r) != every) hit = i;
            dc_release(r);
            dc_release(item);
        }
        if (strcmp(name, "find") == 0) {
            *result = hit >= 0 ? dc_array_get(a, hit) : KV_NULL;
            dc_retain(*result);
        } else if (strcmp(name, "findIndex") == 0) {
            *result = kv_int(hit);
        } else {
            *result = (every ? hit < 0 : hit >= 0) ? KV_TRUE : KV_FALSE;
        }
    } else if (strcmp(name, "reduce") == 0) {
        if (!need_function("reduce", f)) return true;
        uint32_t i = 0;
        KValue acc;
        if (argc >= 2) {
            acc = args[1];
        } else if (len > 0) {
            acc = dc_array_get(a, 0);
            i = 1;
        } else {
            return true;   // [] sin valor inicial: null
        }
        dc_retain(acc);
        for (; i < len && i < dc_array_len(a); i++) {
            KValue item = dc_array_get(a, i);
            dc_retain(item);
            KValue call_args[3] = { acc, item, kv_int(i) };
            KValue next = vm_call(vm, f, call_args, 3);
            dc_release(item);
            dc_release(acc);
            acc = next;
        }
        *result = acc;
    } else if (strcmp(name, "join") == 0) {
        KValue sep = arg_at(args, argc, 0);
        const char* s = dc_is_string(sep) ? dc_string_chars(sep) : ",";
        size_t sep_len = dc_is_string(sep) ? dc_string_len(sep) : 1;
        KValue out = dc_string_new("");
        for (uint32_t i = 0; i < len; i++) {
            if (i) dc_string_append(out, s, sep_len);
            append_text(out, dc_array_get(a, i));
        }
        *result = out;
    } else if (strcmp(name, "includes") == 0 || strcmp(name, "$has") == 0 || strcmp(name, "indexOf") == 0) {
        int64_t hit = -1;   // (valor, desde = 0); desde < 0 cuenta desde el final
        for (int64_t i = clamp_index(arg_at(args, argc, 1), len, 0); i < (int64_t)len && hit < 0; i++)
            if (vm_values_equal(dc_array_get(a, i), f)) hit = i;
        *result = strcmp(name, "indexOf") != 0 ? (hit >= 0 ? KV_TRUE : KV_FALSE) : kv_int(hit);
    } else if (strcmp(name, "slice") == 0) {
        int64_t from = clamp_index(arg_at(args, argc, 0), len, 0);
        int64_t to = clamp_index(arg_at(args, argc, 1), len, len);
        KValue out = dc_array_new(to > from ? (size_t)(to - from) : 0);
        for (int64_t i = from; i < to; i++) dc_array_push(out, dc_array_get(a, i));
        *result = out;
    } else if (is_entries(name)) {
        KValue out = dc_array_new(len);
        for (uint32_t i = 0; i < len; i++) {
            KValue item = dc_array_get(a, i);
            dc_retain(item);
            push_pair(out, kv_int(i), item);
        }
        *result = out;
    } else if (strcmp(name, "at") == 0) {
        // Negativo: desde el final. Fuera del arreglo, null (sin error).
        int64_t i = kv_is_number(f) ? kv_to_int64(f) : 0;
        if (i < 0) i += len;
        if (i >= 0 && i < (int64_t)len) {
            *result = dc_array_get(a, i);
            dc_retain(*result);
        }
    } else if (strcmp(name, "splice") == 0) {
        // splice(desde, cuántos, ...nuevos): da los que quitó.
        int64_t from = clamp_index(f, len, 0);
        int64_t count = argc >= 2 && kv_is_number(args[1]) ? kv_to_int64(args[1]) : (int64_t)len;
        if (argc == 0 || count < 0) count = 0;
        if (count > (int64_t)len - from) count = (int64_t)len - from;
        KValue out = dc_array_new((size_t)count);
        // Lo de detrás se saca entero y se vuelve a poner: lineal en su tamaño.
        KValue tail = dc_array_new((size_t)(len - from));
        for (int64_t i = from; i < (int64_t)len; i++) dc_array_push(i < from + count ? out : tail, dc_array_get(a, i));
        for (int64_t i = from; i < (int64_t)len; i++) dc_release(dc_array_pop(a));
        for (size_t i = 2; i < argc; i++) dc_array_push(a, args[i]);
        for (uint32_t i = 0; i < dc_array_len(tail); i++) dc_array_push(a, dc_array_get(tail, i));
        dc_release(tail);
        *result = out;
    } else if (strcmp(name, "concat") == 0) {
        KValue out = dc_array_new(len);
        for (uint32_t i = 0; i < len; i++) dc_array_push(out, dc_array_get(a, i));
        for (size_t k = 0; k < argc; k++) {
            if (!dc_is_array(args[k])) { dc_array_push(out, args[k]); continue; }
            for (uint32_t i = 0; i < dc_array_len(args[k]); i++) dc_array_push(out, dc_array_get(args[k], i));
        }
        *result = out;
    } else if (strcmp(name, "flat") == 0) {
        KValue out = dc_array_new(len);
        for (uint32_t i = 0; i < len; i++) {
            KValue item = dc_array_get(a, i);
            if (!dc_is_array(item)) { dc_array_push(out, item); continue; }
            for (uint32_t k = 0; k < dc_array_len(item); k++) dc_array_push(out, dc_array_get(item, k));
        }
        *result = out;
    } else if (strcmp(name, "reverse") == 0) {
        for (uint32_t i = 0, j = len ? len - 1 : 0; i < j; i++, j--) {
            KValue x = dc_array_get(a, i), y = dc_array_get(a, j);
            dc_retain(x);
            dc_array_set(a, i, y);
            dc_array_set(a, j, x);
            dc_release(x);
        }
        dc_retain(a);
        *result = a;
    } else if (strcmp(name, "sort") == 0) {
        SortCtx ctx = { vm, vm_is_callable(f) ? f : KV_NULL };
        KValue* items = malloc((len ? len : 1) * 2 * sizeof *items);
        if (items) {
            for (uint32_t i = 0; i < len; i++) { items[i] = dc_array_get(a, i); dc_retain(items[i]); }
            merge_sort(&ctx, items, items + len, len);
            // El comparador pudo cambiar el arreglo: se escriben solo los que caben.
            for (uint32_t i = 0; i < len && i < dc_array_len(a); i++) dc_array_set(a, i, items[i]);
            for (uint32_t i = 0; i < len; i++) dc_release(items[i]);
            free(items);
        }
        dc_retain(a);
        *result = a;
    } else {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- textos

// Dónde está t en s desde el carácter `from` (sin él, el principio; negativo:
// desde el final, como slice), o NULL.
static const char* find_text(const char* s, size_t len, const char* t, size_t t_len, KValue from) {
    if (!t) return NULL;
    int64_t start = kv_is_number(from) ? clamp_index(from, (int64_t)utf8_count(s, len), 0) : 0;
    size_t at = utf8_offset(s, len, start);
    return memmem(s + at, len - at, t, t_len);   // no strstr: el texto puede llevar bytes 0
}

static KValue replace_text(const char* s, size_t len, const char* from, size_t from_len,
                           const char* to, size_t to_len, bool all) {
    KValue out = dc_string_new("");
    size_t i = 0;
    bool done = false;
    while (i < len) {
        const char* hit = !done && from_len ? memmem(s + i, len - i, from, from_len) : NULL;
        if (!hit) break;
        dc_string_append(out, s + i, (size_t)(hit - (s + i)));
        dc_string_append(out, to, to_len);
        i = (size_t)(hit - s) + from_len;
        if (!all) done = true;
    }
    if (i < len) dc_string_append(out, s + i, len - i);
    return out;
}

static bool string_method(KValue str, const char* name, const KValue* args, size_t argc, KValue* result) {
    const char* s = dc_string_chars(str);
    size_t len = dc_string_len(str);
    KValue a0 = arg_at(args, argc, 0);
    const char* t = dc_is_string(a0) ? dc_string_chars(a0) : NULL;
    size_t tl = t ? dc_string_len(a0) : 0;
    if (strcmp(name, "toUpperCase") == 0 || strcmp(name, "toLowerCase") == 0) {
        bool upper = name[2] == 'U';
        char* copy = malloc(len + 1);
        if (!copy) return true;
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)s[i];
            copy[i] = (char)(c < 128 ? (upper ? (c >= 'a' && c <= 'z' ? c - 32 : c)
                                              : (c >= 'A' && c <= 'Z' ? c + 32 : c)) : c);
        }
        *result = dc_string_new_len(copy, len);
        free(copy);
    } else if (strcmp(name, "trim") == 0) {
        size_t a = 0, b = len;
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r')) b--;
        *result = dc_string_new_len(s + a, b - a);
    } else if (strcmp(name, "split") == 0) {
        KValue out = dc_array_new(8);
        if (tl == 0) {
            vm_string_chars(str, out);   // sin separador (o ""): cada carácter
        } else {
            size_t i = 0;
            for (;;) {
                const char* hit = memmem(s + i, len - i, t, tl);
                size_t end = hit ? (size_t)(hit - s) : len;
                KValue part = dc_string_new_len(s + i, end - i);
                dc_array_push(out, part);
                dc_release(part);
                if (!hit) break;
                i = end + tl;
            }
        }
        *result = out;
    } else if (is_entries(name)) {
        KValue chars = dc_array_new(len), out = dc_array_new(len);
        vm_string_chars(str, chars);
        for (uint32_t i = 0; i < dc_array_len(chars); i++) {
            KValue ch = dc_array_get(chars, i);
            dc_retain(ch);
            push_pair(out, kv_int(i), ch);
        }
        dc_release(chars);
        *result = out;
    } else if (strcmp(name, "includes") == 0 || strcmp(name, "$has") == 0) {
        *result = find_text(s, len, t, tl, arg_at(args, argc, 1)) ? KV_TRUE : KV_FALSE;
    } else if (strcmp(name, "startsWith") == 0) {
        *result = t && tl <= len && memcmp(s, t, tl) == 0 ? KV_TRUE : KV_FALSE;
    } else if (strcmp(name, "endsWith") == 0) {
        *result = t && tl <= len && memcmp(s + len - tl, t, tl) == 0 ? KV_TRUE : KV_FALSE;
    } else if (strcmp(name, "indexOf") == 0) {
        const char* hit = find_text(s, len, t, tl, arg_at(args, argc, 1));
        *result = kv_int(hit ? (int64_t)utf8_count(s, (size_t)(hit - s)) : -1);
    } else if (strcmp(name, "slice") == 0) {
        int64_t chars = (int64_t)utf8_count(s, len);
        int64_t from = clamp_index(a0, chars, 0);
        int64_t to = clamp_index(arg_at(args, argc, 1), chars, chars);
        size_t a = utf8_offset(s, len, from), b = utf8_offset(s, len, to > from ? to : from);
        *result = dc_string_new_len(s + a, b - a);
    } else if (strcmp(name, "replace") == 0 || strcmp(name, "replaceAll") == 0) {
        KValue a1 = arg_at(args, argc, 1);
        char to[KV_NUMBER_TEXT_MAX];
        const char* with = dc_is_string(a1) ? dc_string_chars(a1) : "";
        size_t with_len = dc_is_string(a1) ? dc_string_len(a1) : 0;
        if (!dc_is_string(a1) && kv_is_number(a1)) {
            vm_concat_text(a1, to, sizeof to);
            with = to;
            with_len = strlen(to);
        }
        *result = replace_text(s, len, t ? t : "", tl, with, with_len, name[7] == 'A');
    } else if (strcmp(name, "padStart") == 0 || strcmp(name, "padEnd") == 0) {
        // padStart(ancho, relleno = " "): hasta `ancho` caracteres.
        int64_t missing = (kv_is_number(a0) ? kv_to_int64(a0) : 0) - (int64_t)utf8_count(s, len);
        KValue a1 = arg_at(args, argc, 1);
        const char* fill = dc_is_string(a1) ? dc_string_chars(a1) : " ";
        size_t fill_len = strlen(fill);
        if (missing > ((int64_t)64 << 20)) {
            SCRIPT_ERROR("%s: the text would be too long (%lld characters)", name, (long long)missing);
            *result = KV_NULL;
            return true;
        }
        KValue out = dc_string_new("");
        if (name[3] == 'E') dc_string_append(out, s, len);
        for (size_t at = 0; missing > 0 && fill_len > 0; missing--) {
            size_t n = 1;
            while (at + n < fill_len && ((unsigned char)fill[at + n] & 0xC0) == 0x80) n++;
            dc_string_append(out, fill + at, n);
            at = at + n < fill_len ? at + n : 0;
        }
        if (name[3] == 'S') dc_string_append(out, s, len);
        *result = out;
    } else if (strcmp(name, "repeat") == 0) {
        int64_t n = kv_is_number(a0) ? kv_to_int64(a0) : 0;
        // Un límite (256 MB) para que "x".repeat(1e18) dé un error y no
        // se coma la memoria.
        if (n > 0 && len > 0 && (uint64_t)n > ((uint64_t)256 << 20) / len) {
            SCRIPT_ERROR("repeat: the text would be too long (%lld × %zu bytes)", (long long)n, (size_t)len);
            *result = KV_NULL;
            return true;
        }
        KValue out = dc_string_new("");
        for (int64_t i = 0; i < n; i++) dc_string_append(out, s, len);
        *result = out;
    } else {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- números

static bool number_method(KValue n, const char* name, const KValue* args, size_t argc, KValue* result) {
    if (strcmp(name, "toFixed") == 0) {
        KValue d = arg_at(args, argc, 0);
        int digits = kv_is_number(d) ? kv_num_to_int(kv_to_number(d)) : 0;
        if (digits < 0) digits = 0;
        if (digits > 20) digits = 20;
        // Mitades hacia fuera, como JavaScript ((2.5).toFixed(0) es "3"; printf da "2").
        double scale = pow(10.0, digits), x = kv_to_number(n);
        double rounded = fabs(x * scale) < 1e15 ? round(x * scale) / scale : x;
        char buffer[96];
        snprintf(buffer, sizeof buffer, "%.*f", digits, rounded);
        *result = dc_string_new(buffer);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- objetos

typedef struct { KValue object, out; const KValue* skip; size_t skip_count; } Collect;

static bool collect_entry(const char* key, KValue value, void* data) {
    Collect* c = data;
    if (vm_hidden_field(c->object, key)) return true;
    dc_retain(value);
    push_pair(c->out, dc_string_new(key), value);
    return true;
}

static bool collect_others(const char* key, KValue value, void* data) {
    Collect* c = data;
    for (size_t i = 0; i < c->skip_count; i++)
        if (dc_is_string(c->skip[i]) && strcmp(dc_string_chars(c->skip[i]), key) == 0) return true;
    if (!vm_hidden_field(c->object, key)) dc_dict_put(c->out, key, value);
    return true;
}

static bool collect_key(const char* key, KValue value, void* data) {
    (void)value;
    Collect* c = data;
    if (vm_hidden_field(c->object, key)) return true;
    KValue text = dc_string_new(key);
    dc_array_push(c->out, text);
    dc_release(text);
    return true;
}

static bool collect_value(const char* key, KValue value, void* data) {
    Collect* c = data;
    if (!vm_hidden_field(c->object, key)) dc_array_push(c->out, value);
    return true;
}

// Los campos de un objeto. Un campo suyo que se llame igual gana (lo mira
// quien llama).
static bool object_method(KValue object, const char* name, const KValue* args, size_t argc, KValue* result) {
    if (is_has(name)) {
        KValue key = arg_at(args, argc, 0);
        const char* text = dc_is_string(key) ? dc_string_chars(key) : NULL;
        *result = text && dc_dict_has(object, text) && !vm_hidden_field(object, text) ? KV_TRUE : KV_FALSE;
        return true;
    }
    if (is_entries(name)) {
        Collect c = { .object = object, .out = dc_array_new(8) };
        dc_dict_foreach(object, collect_entry, &c);
        *result = c.out;
        return true;
    }
    if (strcmp(name, "without") == 0) {   // otro objeto, sin esas claves
        Collect c = { .object = object, .out = dc_tree_new(), .skip = args, .skip_count = argc };
        dc_dict_foreach(object, collect_others, &c);
        *result = c.out;
        return true;
    }
    bool keys = strcmp(name, "keys") == 0;
    if (!keys && strcmp(name, "values") != 0) return false;
    KValue out = dc_array_new(8);
    Collect c = { .object = object, .out = out };
    dc_dict_foreach(object, keys ? collect_key : collect_value, &c);
    *result = out;
    return true;
}

bool vm_builtin_method(VM* vm, KValue self, const char* name, const KValue* args, size_t argc,
                       KValue* result) {
    *result = KV_NULL;
    if (!name) return false;
    if (dc_is_array(self)) return array_method(vm, self, name, args, argc, result);
    if (dc_is_string(self)) return string_method(self, name, args, argc, result);
    if (kv_is_number(self)) return number_method(self, name, args, argc, result);
    if (dc_is_dict(self)) return object_method(self, name, args, argc, result);
    return false;
}
