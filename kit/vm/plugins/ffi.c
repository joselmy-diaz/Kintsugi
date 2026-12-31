// Plugin ffi: llama funciones de cualquier biblioteca C desde un script, sin
// escribir un plugin (libffi).
//
//   var libc = ffi.open("libc.so.6");
//   var strlen = ffi.func(libc, "strlen", "size_t", ["string"]);
//   strlen("hola")                         // 4: la función es un objeto llamable
//   var printf = ffi.func(libc, "printf", "int", ["string"], {variadic: true});
//   printf("%s tiene %d años\n", "Ana", 30);
//
//   ffi.open(path)                 {path, handle}; null abre el propio programa
//   ffi.close(lib)                 true si se cerró (sus funciones dejan de valer)
//   ffi.func(lib, name, returns, [args], options)
//                                  {__call, name, library, address, returns, args, variadic}
//   ffi.call(f, ...)               lo mismo que f(...)
//   ffi.symbol(lib, name)          dirección (número) o null
//   ffi.string(pointer [, len])    lee un char* como texto
//   ffi.types()                    nombres de los tipos
//
// Tipos: void bool char short ushort int uint long ulong int8 … uint64 size_t
// ssize_t float double string pointer. "string" pasa un texto como char* (y
// copia el char* devuelto); "pointer" es una dirección como número (null es
// NULL). En las funciones variadic, los argumentos de más van según su valor:
// entero → int64, decimal → double, texto → char*, bool → int, null → NULL.
//
// Es inseguro por naturaleza (tipos mal declarados o punteros falsos rompen el
// proceso), así que no se da a los scripts instalados en el demonio.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <ffi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "logging.h"

KFN_PLUGIN_NAME("ffi");
KFN_PLUGIN_VERSION("1.0.0");
KFN_PLUGIN_DESC("Call functions of C libraries (libffi)");

#define FFI_ARGS_MAX 32

typedef enum { K_VOID, K_BOOL, K_SINT, K_UINT, K_FLOAT, K_DOUBLE, K_STRING, K_POINTER } Clase;

typedef struct {
    const char* nombre;
    ffi_type*   tipo;
    Clase       clase;
} TipoC;

static const TipoC TIPOS[] = {
    { "void", &ffi_type_void, K_VOID },
    { "bool", &ffi_type_uint8, K_BOOL },
    { "char", &ffi_type_schar, K_SINT },
    { "short", &ffi_type_sshort, K_SINT },
    { "ushort", &ffi_type_ushort, K_UINT },
    { "int", &ffi_type_sint, K_SINT },
    { "uint", &ffi_type_uint, K_UINT },
    { "long", &ffi_type_slong, K_SINT },
    { "ulong", &ffi_type_ulong, K_UINT },
    { "int8", &ffi_type_sint8, K_SINT },
    { "uint8", &ffi_type_uint8, K_UINT },
    { "int16", &ffi_type_sint16, K_SINT },
    { "uint16", &ffi_type_uint16, K_UINT },
    { "int32", &ffi_type_sint32, K_SINT },
    { "uint32", &ffi_type_uint32, K_UINT },
    { "int64", &ffi_type_sint64, K_SINT },
    { "uint64", &ffi_type_uint64, K_UINT },
#if SIZE_MAX == UINT64_MAX
    { "size_t", &ffi_type_uint64, K_UINT },
    { "ssize_t", &ffi_type_sint64, K_SINT },
#else
    { "size_t", &ffi_type_uint32, K_UINT },
    { "ssize_t", &ffi_type_sint32, K_SINT },
#endif
    { "float", &ffi_type_float, K_FLOAT },
    { "double", &ffi_type_double, K_DOUBLE },
    { "string", &ffi_type_pointer, K_STRING },
    { "pointer", &ffi_type_pointer, K_POINTER },
};
#define N_TIPOS (sizeof TIPOS / sizeof TIPOS[0])

static const TipoC* tipo_nombre(const char* n) {
    for (size_t i = 0; i < N_TIPOS; i++)
        if (strcmp(TIPOS[i].nombre, n) == 0) return &TIPOS[i];
    return NULL;
}

static const TipoC* tipo_de(KValue nombre) {
    return dc_is_string(nombre) ? tipo_nombre(dc_string_chars(nombre)) : NULL;
}

// Un argumento ya convertido al tipo de C.
typedef union {
    int8_t i8; uint8_t u8; int16_t i16; uint16_t u16;
    int32_t i32; uint32_t u32; int64_t i64; uint64_t u64;
    float f; double d; void* p;
} ValorC;

static uint32_t num_args(KValue args) {
    return dc_is_array(args) ? dc_array_len(args) : 0;
}

static int64_t entero(KValue v) {
    return kv_is_true(v) ? 1 : kv_is_false(v) ? 0 : kv_to_int64(v);
}

static void* direccion(KValue obj, const char* campo) {
    KValue v = dc_is_dict(obj) ? dc_dict_get(obj, campo) : KV_NULL;
    return kv_is_number(v) ? (void*)(intptr_t)kv_to_int64(v) : NULL;
}

static KValue numero_puntero(void* p) {
    return p ? kv_int((int64_t)(intptr_t)p) : KV_NULL;
}

// Convierte v al tipo t. false (con el error ya mostrado) si no se puede.
static bool a_c(const TipoC* t, KValue v, ValorC* out, const char* fn, uint32_t i) {
    memset(out, 0, sizeof *out);
    switch (t->clase) {
        case K_BOOL: out->u8 = kv_is_true(v) || (kv_is_number(v) && kv_to_number(v) != 0); return true;
        case K_SINT:
        case K_UINT: {
            if (!kv_is_number(v) && !kv_is_bool(v)) break;
            int64_t n = entero(v);
            switch (t->tipo->size) {
                case 1: out->i8 = (int8_t)n; break;
                case 2: out->i16 = (int16_t)n; break;
                case 4: out->i32 = (int32_t)n; break;
                default: out->i64 = n; break;
            }
            return true;
        }
        case K_FLOAT: if (!kv_is_number(v)) break; out->f = (float)kv_to_number(v); return true;
        case K_DOUBLE: if (!kv_is_number(v)) break; out->d = kv_to_number(v); return true;
        case K_STRING:
            if (kv_is_null(v)) return true;
            if (!dc_is_string(v)) break;
            out->p = (void*)dc_string_chars(v);   // prestado mientras dura la llamada
            return true;
        case K_POINTER:
            if (kv_is_null(v)) return true;
            if (dc_is_string(v)) { out->p = (void*)dc_string_chars(v); return true; }
            if (!kv_is_number(v)) break;
            out->p = (void*)(intptr_t)kv_to_int64(v);
            return true;
        case K_VOID: break;
    }
    LOG_ERROR("%s: argument %u should be %s", fn, i + 1, t->nombre);
    return false;
}

// Tipo de un argumento de más en una función variadic, según su valor.
static const TipoC* tipo_variadic(KValue v) {
    if (dc_is_string(v) || kv_is_null(v)) return tipo_nombre("pointer");
    if (kv_is_double(v)) return tipo_nombre("double");
    if (kv_is_bool(v)) return tipo_nombre("int");
    return tipo_nombre("int64");
}

static KValue de_c(const TipoC* t, const ValorC* r, ffi_arg bruto) {
    switch (t->clase) {
        case K_VOID: return KV_NULL;
        case K_BOOL: return kv_bool((bruto & 0xff) != 0);
        case K_SINT:
            switch (t->tipo->size) {
                case 1: return kv_int((int8_t)bruto);
                case 2: return kv_int((int16_t)bruto);
                case 4: return kv_int((int32_t)bruto);
                default: return kv_int(r->i64);
            }
        case K_UINT:
            switch (t->tipo->size) {
                case 1: return kv_int((uint8_t)bruto);
                case 2: return kv_int((uint16_t)bruto);
                case 4: return kv_int((uint32_t)bruto);
                default: return kv_int((int64_t)r->u64);
            }
        case K_FLOAT: return kv_double(r->f);
        case K_DOUBLE: return kv_double(r->d);
        case K_STRING: return r->p ? dc_string_new((const char*)r->p) : KV_NULL;
        case K_POINTER: return numero_puntero(r->p);
    }
    return KV_NULL;
}

// Llama a la función descrita por f con los argumentos argv[0..n).
static KValue llamar(KValue f, const KValue* argv, uint32_t n) {
    void* dir = direccion(f, "address");
    KValue nombre = dc_is_dict(f) ? dc_dict_get(f, "name") : KV_NULL;
    char fn[96];
    snprintf(fn, sizeof fn, "ffi %s", dc_is_string(nombre) ? dc_string_chars(nombre) : "function");
    if (!dir) {
        LOG_ERROR("%s: not an ffi function (make one with ffi.func)", fn);
        return KV_NULL;
    }
    const TipoC* ret = tipo_de(dc_dict_get(f, "returns"));
    KValue lista = dc_dict_get(f, "args");
    uint32_t fijos = num_args(lista);
    bool variadic = kv_is_true(dc_dict_get(f, "variadic"));
    if (!ret || fijos > FFI_ARGS_MAX) {
        LOG_ERROR("%s: broken description", fn);
        return KV_NULL;
    }
    if (n < fijos || (!variadic && n > fijos)) {
        LOG_ERROR("%s: expects %u argument%s%s, got %u", fn, fijos, fijos == 1 ? "" : "s",
                  variadic ? " or more" : "", n);
        return KV_NULL;
    }
    if (n > FFI_ARGS_MAX) {
        LOG_ERROR("%s: at most %d arguments", fn, FFI_ARGS_MAX);
        return KV_NULL;
    }
    ffi_type* tipos[FFI_ARGS_MAX];
    ValorC valores[FFI_ARGS_MAX];
    void* punteros[FFI_ARGS_MAX];
    for (uint32_t i = 0; i < n; i++) {
        const TipoC* t = i < fijos ? tipo_de(dc_array_get(lista, i)) : tipo_variadic(argv[i]);
        if (!t || t->clase == K_VOID) {
            LOG_ERROR("%s: broken description", fn);
            return KV_NULL;
        }
        if (!a_c(t, argv[i], &valores[i], fn, i)) return KV_NULL;
        tipos[i] = t->tipo;
        punteros[i] = &valores[i];
    }
    ffi_cif cif;
    ffi_status st = variadic ? ffi_prep_cif_var(&cif, FFI_DEFAULT_ABI, fijos, n, ret->tipo, tipos)
                             : ffi_prep_cif(&cif, FFI_DEFAULT_ABI, n, ret->tipo, tipos);
    if (st != FFI_OK) {
        LOG_ERROR("%s: libffi could not prepare the call (%d)", fn, (int)st);
        return KV_NULL;
    }
    union { ffi_arg bruto; ValorC v; } r;
    memset(&r, 0, sizeof r);
    ffi_call(&cif, FFI_FN(dir), &r, punteros);
    return de_c(ret, &r.v, r.bruto);
}

// __call de cada función: self es su objeto descriptor.
static KValue llamar_objeto(KContext* ctx, KValue args, KValue self) {
    if (!kfn_outside_daemon(ctx, "ffi.call")) return KV_NULL;
    uint32_t n = num_args(args);
    KValue argv[FFI_ARGS_MAX + 1];
    for (uint32_t i = 0; i < n && i <= FFI_ARGS_MAX; i++) argv[i] = dc_array_get(args, i);
    return llamar(self, argv, n > FFI_ARGS_MAX ? FFI_ARGS_MAX + 1 : n);
}

// ---------------------------------------------------------------- funciones

KFN_ARGS(ffi_open) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(ffi_open) { return "Open a C library: ffi.open(\"libm.so.6\") (null: the program itself)"; }
KFN_FUN(ffi_open) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "ffi.open")) return KV_NULL;
    KValue p = kfn_arg(args, 0);
    const char* ruta = dc_is_string(p) ? dc_string_chars(p) : NULL;
    if (!ruta && !kv_is_null(p)) {
        LOG_ERROR("ffi.open: the path should be a string (or null for the program itself)");
        return KV_NULL;
    }
    void* h = dlopen(ruta, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        LOG_ERROR("ffi.open: %s", dlerror());
        return KV_NULL;
    }
    KValue lib = dc_tree_new();
    kfn_put(lib, "path", dc_string_new(ruta ? ruta : ""));
    dc_dict_put(lib, "handle", numero_puntero(h));
    return lib;
}

KFN_ARGS(ffi_close) {
    Args* a = argsNew(1);
    argAdd(a, "library", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(ffi_close) { return "Close a library opened with ffi.open (its functions stop working)"; }
KFN_FUN(ffi_close) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "ffi.close")) return KV_FALSE;
    KValue lib = kfn_arg(args, 0);
    void* h = direccion(lib, "handle");
    if (!h) return KV_FALSE;
    bool ok = dlclose(h) == 0;
    dc_dict_put(lib, "handle", KV_NULL);
    return kv_bool(ok);
}

static void* buscar(KValue lib, KValue nombre, const char* fn) {
    void* h = direccion(lib, "handle");
    if (!h || !dc_is_string(nombre)) {
        LOG_ERROR("ffi.%s: use ffi.%s(library, \"name\") with a library from ffi.open", fn, fn);
        return NULL;
    }
    dlerror();
    void* s = dlsym(h, dc_string_chars(nombre));
    if (!s) LOG_ERROR("ffi.%s: %s", fn, dlerror());
    return s;
}

KFN_ARGS(ffi_symbol) {
    Args* a = argsNew(2);
    argAdd(a, "library", ARG_ANY, KV_NULL);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(ffi_symbol) { return "Address of a symbol of the library (a number), or null"; }
KFN_FUN(ffi_symbol) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "ffi.symbol")) return KV_NULL;
    return numero_puntero(buscar(kfn_arg(args, 0), kfn_arg(args, 1), "symbol"));
}

KFN_ARGS(ffi_func) {
    Args* a = argsNew(5);
    argAdd(a, "library", ARG_ANY, KV_NULL);
    argAdd(a, "name", ARG_STR, KV_NULL);
    argAdd(a, "returns", ARG_STR, dc_string_new("void"));
    argAdd(a, "args", ARG_ARR, dc_array_new(0));
    argAdd(a, "options", ARG_ANY, dc_tree_new());
    return a;
}
KFN_DESC(ffi_func) {
    return "C function as a callable object: ffi.func(lib, \"cos\", \"double\", [\"double\"], {variadic: false})";
}
KFN_FUN(ffi_func) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "ffi.func")) return KV_NULL;
    KValue lib = kfn_arg(args, 0), nombre = kfn_arg(args, 1);
    KValue ret = num_args(args) > 2 ? kfn_arg(args, 2) : KV_NULL;
    KValue lista = kfn_arg(args, 3), op = kfn_arg(args, 4);
    void* dir = buscar(lib, nombre, "func");
    if (!dir) return KV_NULL;
    KValue ret_nombre = kv_is_null(ret) ? dc_string_new("void") : (dc_retain(ret), ret);
    const TipoC* t = tipo_de(ret_nombre);
    if (!t) {
        LOG_ERROR("ffi.func: unknown return type (see ffi.types())");
        dc_release(ret_nombre);
        return KV_NULL;
    }
    uint32_t n = num_args(lista);
    if (!kv_is_null(lista) && !dc_is_array(lista)) {
        LOG_ERROR("ffi.func: the argument types go in an array: [\"int\", \"string\"]");
        dc_release(ret_nombre);
        return KV_NULL;
    }
    if (n > FFI_ARGS_MAX) {
        LOG_ERROR("ffi.func: at most %d arguments", FFI_ARGS_MAX);
        dc_release(ret_nombre);
        return KV_NULL;
    }
    KValue tipos = dc_array_new(n);
    for (uint32_t i = 0; i < n; i++) {
        KValue ti = dc_array_get(lista, i);
        const TipoC* tc = tipo_de(ti);
        if (!tc || tc->clase == K_VOID) {
            LOG_ERROR("ffi.func: argument %u has an unknown type (see ffi.types())", i + 1);
            dc_release(tipos);
            dc_release(ret_nombre);
            return KV_NULL;
        }
        dc_array_push(tipos, ti);
    }
    bool variadic = kv_is_true(op) || (dc_is_dict(op) && kv_is_true(dc_dict_get(op, "variadic")));
    KValue f = dc_tree_new();
    kfn_put(f, "__call", newFunction(llamar_objeto));
    dc_dict_put(f, "name", nombre);
    KValue ruta = dc_is_dict(lib) ? dc_dict_get(lib, "path") : KV_NULL;
    dc_dict_put(f, "library", ruta);
    dc_dict_put(f, "address", numero_puntero(dir));
    dc_dict_put(f, "returns", ret_nombre);
    dc_release(ret_nombre);
    dc_dict_put(f, "args", tipos);
    dc_release(tipos);
    dc_dict_put(f, "variadic", kv_bool(variadic));
    return f;
}

KFN_ARGS(ffi_call) {
    Args* a = argsNew(2);
    argAdd(a, "function", ARG_ANY, KV_NULL);
    argAdd(a, "args", ARG_REST, KV_NULL);
    return a;
}
KFN_DESC(ffi_call) { return "Call a function made with ffi.func: ffi.call(f, 1, 2) is f(1, 2)"; }
KFN_FUN(ffi_call) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "ffi.call")) return KV_NULL;
    uint32_t n = num_args(args);
    if (n == 0) {
        LOG_ERROR("ffi.call: use ffi.call(function, ...)");
        return KV_NULL;
    }
    KValue argv[FFI_ARGS_MAX + 1];
    uint32_t m = 0;
    for (uint32_t i = 1; i < n && m <= FFI_ARGS_MAX; i++) argv[m++] = dc_array_get(args, i);
    return llamar(dc_array_get(args, 0), argv, m);
}

KFN_ARGS(ffi_string) {
    Args* a = argsNew(2);
    argAdd(a, "pointer", ARG_NUM, KV_NULL);
    argAdd(a, "length", ARG_NUM, KV_NULL);
    return a;
}
KFN_DESC(ffi_string) { return "Text at a char* address (up to the first 0, or length bytes)"; }
KFN_FUN(ffi_string) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "ffi.string")) return KV_NULL;
    KValue p = kfn_arg(args, 0), len = kfn_arg(args, 1);
    if (!kv_is_number(p) || kv_to_int64(p) == 0) return KV_NULL;
    const char* c = (const char*)(intptr_t)kv_to_int64(p);
    if (kv_is_number(len)) {
        int64_t l = kv_to_int64(len);
        if (l < 0) l = 0;
        char* copia = strndup(c, (size_t)l);
        if (!copia) return KV_NULL;
        KValue s = dc_string_new(copia);
        free(copia);
        return s;
    }
    return dc_string_new(c);
}

KFN_DESC(ffi_types) { return "Names of the C types that ffi.func accepts"; }
KFN_FUN(ffi_types) {
    (void)ctx; (void)args; (void)self;
    KValue a = dc_array_new(N_TIPOS);
    for (size_t i = 0; i < N_TIPOS; i++) {
        KValue s = dc_string_new(TIPOS[i].nombre);
        dc_array_push(a, s);
        dc_release(s);
    }
    return a;
}
