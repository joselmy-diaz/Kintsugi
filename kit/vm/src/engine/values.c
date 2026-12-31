/**
 * @file values.c
 * @brief Los valores de un script: igualdad y verdad, su texto, sus campos,
 *        los closures y la copia de lo que llega de otro hilo.
 *
 * No depende de la ejecución (ni de core.c ni de executor.c): solo de DataCore.
 */
#include "VMInstruction.h"
#include "utils/string_utils.h"
#include "utf8.h"
#include <stdio.h>
#include <string.h>
#include "small_object.h"

// ---------------------------------------------------------------- igualdad y verdad

bool vm_values_equal(KValue a, KValue b) {
    if (kv_is_number(a) && kv_is_number(b)) return kv_to_number(a) == kv_to_number(b);
    if (dc_is_string(a) && dc_is_string(b))
        return dc_string_len(a) == dc_string_len(b) &&
               memcmp(dc_string_chars(a), dc_string_chars(b), dc_string_len(a)) == 0;
    return kv_same(a, b);
}

bool vm_truthy(KValue v) {
    if (kv_is_null(v) || kv_is_false(v)) return false;
    if (kv_is_number(v)) return kv_to_number(v) != 0.0;
    if (dc_is_string(v)) return dc_string_len(v) > 0;
    return true;
}

// ---------------------------------------------------------------- closures y campos

KValue vm_closure_function(KValue value) {
    KValue function, env;
    if (closure_parts(value, &function, &env)) return function;
    if (!dc_is_dict(value)) return KV_NULL;
    KValue fn = dc_dict_get(value, "__call");
    return kv_type(fn) == TYPE_USER_FUNCTION ? fn : KV_NULL;
}

bool vm_is_closure(KValue value) {
    return !kv_is_null(vm_closure_function(value)) && dc_is_array(dc_dict_get(value, "__env"));
}

bool vm_hidden_field(KValue object, const char* key) {
    if (key[0] != '_' || key[1] != '_') return false;   // casi siempre acaba aquí
    if (strcmp(key, "__call") != 0 && strcmp(key, "__env") != 0) return false;
    return vm_is_closure(object);
}

KValue vm_field_get(KValue object, const char* key) {
    return dc_is_dict(object) && !vm_hidden_field(object, key) ? dc_dict_get(object, key) : KV_NULL;
}

bool vm_is_callable(KValue value) {
    uint8_t type = kv_type(value);
    if (type == TYPE_USER_FUNCTION || type == TYPE_FUNCTION) return true;
    if (!dc_is_dict(value)) return false;
    uint8_t call = kv_type(dc_dict_get(value, "__call"));
    return call == TYPE_USER_FUNCTION || call == TYPE_FUNCTION;
}

KValue vm_path_step(KValue current, KValue step) {
    if (kv_is_number(step))
        return dc_is_array(current) ? dc_array_get(current, kv_to_int64(step)) : KV_NULL;
    const char* key = dc_is_string(step) ? dc_string_chars(step) : "";
    KValue* small = small_field(current, key);
    if (small) return *small;
    if (dc_is_dict(current)) return vm_hidden_field(current, key) ? KV_NULL : dc_dict_get(current, key);
    // a.length y s.length (un objeto puede tener su propio campo length).
    if (strcmp(key, "length") == 0) {
        if (dc_is_array(current)) return kv_int(dc_array_len(current));
        if (dc_is_string(current))
            return kv_int((int64_t)utf8_count(dc_string_chars(current), dc_string_len(current)));
    }
    return KV_NULL;
}

// ---------------------------------------------------------------- textos

void vm_concat_text(KValue v, char* out, size_t size) {
    if (kv_type(v) == TYPE_BOOL_T) { snprintf(out, size, "true"); return; }
    if (kv_type(v) == TYPE_BOOL_F) { snprintf(out, size, "false"); return; }
    if (!kv_is_number(v)) { snprintf(out, size, "[%s]", dc_kind_name(v)); return; }
    if (kv_is_int(v)) { snprintf(out, size, "%lld", (long long)kv_to_int64(v)); return; }
    kv_number_text(kv_to_number(v), out, size);
}

void vm_string_chars(KValue str, KValue out) {
    const char* s = dc_string_chars(str);
    size_t len = dc_string_len(str);
    for (size_t i = 0; i < len;) {
        size_t n = 1;
        while (i + n < len && ((unsigned char)s[i + n] & 0xC0) == 0x80) n++;
        KValue ch = dc_string_new_len(s + i, n);
        dc_array_push(out, ch);
        dc_release(ch);
        i += n;
    }
}

int vm_string_compare(KValue a, KValue b) {
    size_t la = dc_string_len(a), lb = dc_string_len(b);
    int r = memcmp(dc_string_chars(a), dc_string_chars(b), la < lb ? la : lb);
    return r ? r : la < lb ? -1 : la > lb;
}

int64_t vm_string_length(KValue str) {
    return (int64_t)utf8_count(dc_string_chars(str), dc_string_len(str));
}

KValue vm_string_at(KValue str, int64_t index) {
    const char* s = dc_string_chars(str);
    size_t len = dc_string_len(str);
    if (index < 0) return KV_NULL;
    size_t from = utf8_offset(s, len, index);
    if (from >= len) return KV_NULL;
    return dc_string_new_len(s + from, utf8_offset(s + from, len - from, 1));
}

// ---------------------------------------------------------------- copia de lo que llega de otro hilo

typedef struct {
    KValue out;
    int depth;
} LocalCopy;

static KValue local_copy(KValue v, int depth);

static bool copy_entry(const char* key, KValue value, void* ud) {
    LocalCopy* c = ud;
    KValue copy = local_copy(value, c->depth + 1);
    dc_dict_put(c->out, key, copy);
    dc_release(copy);
    return true;
}

static KValue local_copy(KValue v, int depth) {
    // Muy hondo: lo de dentro se queda compartido (solo se lee).
    if (depth > 64 || !dc_is_frozen(v) || (!dc_is_array(v) && !dc_is_dict(v))) {
        dc_retain(v);
        return v;
    }
    if (dc_is_array(v)) {
        uint32_t n = dc_array_len(v);
        KValue out = dc_array_new(n ? n : 1);
        for (uint32_t i = 0; i < n; i++) {
            KValue copy = local_copy(dc_array_get(v, i), depth + 1);
            dc_array_push(out, copy);
            dc_release(copy);
        }
        return out;
    }
    LocalCopy c = { .out = dc_is_table(v) ? dc_table_new(dc_dict_count(v) + 1) : dc_tree_new(), .depth = depth };
    dc_dict_foreach(v, copy_entry, &c);
    return c.out;
}

KValue vm_local_copy(KValue value) {
    return local_copy(value, 0);
}
