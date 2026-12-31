// Los argumentos de las funciones de los plugins (kintsugi_plugin_api.h).
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"

KValue newFunction(Fun func) {
    return dc_function_new(func);
}

bool kfn_outside_daemon(const KContext* ctx, const char* function) {
    if (!kvm_in_daemon(kctx_vm(ctx))) return true;
    LOG_ERROR("%s is not available to scripts installed in the daemon", function);
    return false;
}

Args* argsNew(int count) {
    if (count < 0) count = 0;
    if (count > 254) count = 254;
    Args* a = calloc(1, sizeof(Args) + sizeof(ArgSpec) * (size_t)count);
    if (!a) return NULL;
    a->spec = (ArgSpec*)(a + 1);   // specs después de la estructura
    a->cap = (uint8_t)count;
    a->restIdx = 255;
    a->ok = true;
    return a;
}

static ArgSpec* spec_next(Args* a, KValue def) {
    if (!a || a->count >= a->cap) {
        dc_release(def);           // nos dieron la referencia: no perderla
        if (a) {
            snprintf(a->err, sizeof(a->err), "too many arguments declared");
            a->ok = false;
        }
        return NULL;
    }
    ArgSpec* s = &a->spec[a->count++];
    s->value = def;
    s->owned = def;
    return s;
}

void argAdd(Args* a, const char* name, ArgType type, KValue def) {
    ArgSpec* s = spec_next(a, def);
    if (!s) return;
    s->name = name;
    s->type = type;
    s->required = kv_is_null(def) && type != ARG_REST;
    if (type == ARG_REST) {
        a->restIdx = (uint8_t)(a->count - 1);
        dc_release(s->owned);
        s->owned = dc_array_new(0);
        s->value = s->owned;
    }
}

static const char* typeName(ArgType t) {
    static const char* names[] = {"Any","Num","Str","Bool","Arr","...Rest"};
    return t <= ARG_REST ? names[t] : "?";
}

static inline bool typeOk(KValue v, ArgType t) {
    if (t == ARG_ANY || t == ARG_REST) return true;
    switch (t) {
        case ARG_NUM:  return kv_is_number(v);
        case ARG_STR:  return dc_is_string(v);
        case ARG_BOOL: return kv_is_bool(v);
        case ARG_ARR:  return dc_is_array(v);
        default:       return false;
    }
}

static bool fail(Args* a, const char* name, const char* why) {
    snprintf(a->err, sizeof(a->err), "'%s' %s", name, why);
    return a->ok = false;
}

bool argsParse(Args* a, KValue args) {
    if (!a || !a->ok) return false;
    bool is_array = dc_is_array(args);
    uint32_t count = is_array ? dc_array_len(args) : !kv_is_null(args);
    for (uint32_t i = 0; i < a->count; i++) {
        ArgSpec* s = &a->spec[i];
        if (s->type == ARG_REST) {
            for (uint32_t k = 0; k < count; k++) dc_array_push(s->owned, is_array ? dc_array_get(args, k) : args);
            continue;
        }
        KValue given = i >= count ? KV_NULL : is_array ? dc_array_get(args, i) : args;
        if (kv_is_null(given)) {
            if (s->required) return fail(a, s->name, "is required");
            continue;
        }
        if (!typeOk(given, s->type)) {
            snprintf(a->err, sizeof(a->err), "'%s': expected %s", s->name, typeName(s->type));
            return a->ok = false;
        }
        s->value = given;
    }
    return true;
}

KValue argNamed(Args* a, const char* name) {
    if (!a || !name) return KV_NULL;
    for (int i = 0; i < a->count; i++)
        if (strcmp(a->spec[i].name, name) == 0) return a->spec[i].value;
    return KV_NULL;
}

KValue argRest(Args* a) {
    return (a && a->restIdx < a->count) ? a->spec[a->restIdx].value : KV_NULL;
}

void argsFree(Args* a) {
    if (!a) return;
    for (int i = 0; i < a->count; i++) dc_release(a->spec[i].owned);
    free(a);
}
