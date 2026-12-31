// Lo que usa un plugin del SDK sin una VM: Args, leer argumentos y opciones,
// y números (base64, en test_base64.c).
#undef NDEBUG
#include <assert.h>
#include "kintsugi_sdk.h"
#include <math.h>

static KValue str(const char* s) { return dc_string_new(s); }

// Los argumentos separados por espacios y un salto de línea.
static KValue console_print(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)self;
    Args* a = argsNew(1);
    argAdd(a, "args", ARG_REST, KV_NULL);
    if (!argsParse(a, args)) {
        printf("Error: %s\n", a->err);
        argsFree(a);
        return KV_NULL;
    }

    KValue out = str("");
    KValue rest = argRest(a);
    uint32_t n = dc_array_len(rest);
    for (uint32_t i = 0; i < n; i++) {
        char* s = obj_to_string(dc_array_get(rest, i));
        dc_string_append(out, s, strlen(s));
        if (i + 1 < n) dc_string_append(out, " ", 1);
        free(s);
    }
    dc_string_append(out, "\n", 1);
    printf("%s", dc_string_chars(out));
    argsFree(a);
    return out;
}

// sumar(a, b)
static KValue sumar(KContext* ctx, KValue args, KValue self) {
    (void)ctx; (void)self;
    Args* a = argsNew(2);
    argAdd(a, "a", ARG_NUM, KV_NULL);
    argAdd(a, "b", ARG_NUM, KV_NULL);
    if (!argsParse(a, args)) {
        printf("Error: %s\n", a->err);
        argsFree(a);
        return KV_NULL;
    }
    double va = kv_to_number(argNamed(a, "a"));
    double vb = kv_to_number(argNamed(a, "b"));
    argsFree(a);
    return kv_double(va + vb);
}

static void expect_str(KValue v, const char* want) {
    assert(dc_is_string(v));
    if (strcmp(dc_string_chars(v), want) != 0) {
        fprintf(stderr, "esperaba \"%s\", obtuve \"%s\"\n", want, dc_string_chars(v));
        assert(0);
    }
    dc_release(v);
}

int main(void) {
    dc_init();
    KContext ctx = {0};

    printf("=== Test 1: print sin args ===\n");
    expect_str(console_print(&ctx, KV_NULL, KV_NULL), "\n");

    printf("=== Test 2: print con un string suelto ===\n");
    KValue hola = str("Hola Mundo!");
    expect_str(console_print(&ctx, hola, KV_NULL), "Hola Mundo!\n");
    dc_release(hola);

    printf("=== Test 3: print con REST ===\n");
    KValue arr = dc_array_new(4);
    KValue items[] = { str("Hola"), str("Joselmy"), kv_int(2025), str("!") };
    for (int i = 0; i < 4; i++) { dc_array_push(arr, items[i]); dc_release(items[i]); }
    expect_str(console_print(&ctx, arr, KV_NULL), "Hola Joselmy 2025 !\n");
    dc_release(arr);

    printf("=== Test 4: valores por defecto y lo que falta ===\n");
    Args* a = argsNew(2);
    argAdd(a, "name", ARG_STR, KV_NULL);
    argAdd(a, "end", ARG_STR, str("!"));
    KValue solo = dc_array_new(1), ana = str("Ana");
    dc_array_push(solo, ana);
    assert(argsParse(a, solo) && strcmp(dc_string_chars(argNamed(a, "end")), "!") == 0);
    assert(strcmp(dc_string_chars(argNamed(a, "name")), "Ana") == 0 && kv_is_null(argNamed(a, "other")));
    argsFree(a);
    a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    assert(!argsParse(a, KV_NULL) && strcmp(a->err, "'name' is required") == 0);
    argsFree(a);
    a = argsNew(1);
    argAdd(a, "name", ARG_NUM, KV_NULL);
    assert(!argsParse(a, solo) && strcmp(a->err, "'name': expected Num") == 0);
    argsFree(a);

    printf("=== Argumentos y opciones sueltos ===\n");
    assert(strcmp(kfn_text(solo, 0), "Ana") == 0 && !kfn_text(solo, 1) && kv_is_null(kfn_arg(KV_NULL, 0)));
    KValue options = dc_tree_new();
    kfn_put(options, "title", str("Demo"));
    kfn_put(options, "width", kv_int(80));
    assert(strcmp(kfn_option_text(options, "title"), "Demo") == 0 && !kfn_option_text(options, "width"));
    assert(kv_number_or(kfn_option(options, "width"), 1) == 80 && kv_number_or(kfn_option(solo, "width"), 1) == 1);
    dc_release(options);
    dc_release(solo);
    dc_release(ana);

    printf("=== Números ===\n");
    assert(kv_is_int(kv_num_value(3.0)) && !kv_is_int(kv_num_value(3.5)));
    assert(!kv_is_int(kv_num_value(1e300)) && !kv_is_int(kv_num_value(NAN)) && !kv_is_int(kv_num_value(INFINITY)));

    printf("=== Test 5: sumar y errores de tipo ===\n");
    KValue nums = dc_array_new(2);
    dc_array_push(nums, kv_int(2));
    dc_array_push(nums, kv_double(0.5));
    KValue r = sumar(&ctx, nums, KV_NULL);
    assert(kv_is_number(r) && kv_to_number(r) == 2.5);
    dc_release(nums);

    KValue malos = dc_array_new(2);
    KValue x = str("x");
    dc_array_push(malos, x);
    dc_array_push(malos, kv_int(1));
    dc_release(x);
    assert(kv_is_null(sumar(&ctx, malos, KV_NULL)));   // 'a': esperaba Num
    dc_release(malos);
    assert(kv_is_null(sumar(&ctx, KV_NULL, KV_NULL)));  // 'a' requerido

    printf("=== Test 6: función como objeto (DcFun) ===\n");
    KValue f = newFunction(sumar);
    assert(kv_type(f) == TYPE_FUNCTION && dc_function_get(f) == sumar);
    dc_release(f);

    printf("OK\n");
    return 0;
}
