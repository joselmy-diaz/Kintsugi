// Números fuera de rango sin comportamiento indefinido
// (docs/implementation/seguridad-memoria.md, hallazgo 3): json_parse con
// 1e999 o 2e45 y las conversiones saturadas de utils/num_cast.h. Con UBSan
// (debug-asan), un (int64_t)d fuera de rango para la prueba.
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "DataCore.h"
#include "utils/json.h"
#include "utils/num_cast.h"

static KValue parse(const char* text) {
    KValue v = KV_NULL;
    char err[128];
    assert(json_parse(text, strlen(text), &v, err, sizeof err));
    return v;
}

int main(void) {
    dc_init();
    // Enteros seguros siguen siendo enteros; lo demás, decimal.
    KValue v = parse("42");
    assert(kv_is_int(v) && kv_to_int64(v) == 42);
    v = parse("1e999");
    assert(kv_is_double(v) && isinf(kv_to_number(v)));
    v = parse("-1e999");
    assert(kv_is_double(v) && isinf(kv_to_number(v)) && kv_to_number(v) < 0);
    v = parse("2e45");
    assert(kv_is_double(v) && kv_to_number(v) == 2e45);
    v = parse("9007199254740993");   // 2^53 + 1: no cabe exacto
    assert(kv_is_double(v));
    v = parse("[1e999, 4.0, -0]");
    assert(dc_array_len(v) == 3 && kv_is_int(dc_array_get(v, 1)));
    dc_release(v);

    assert(kv_num_to_i64(1e300) == INT64_MAX);
    assert(kv_num_to_i64(-1e300) == INT64_MIN);
    assert(kv_num_to_i64(NAN) == 0);
    assert(kv_num_to_i64(INFINITY) == INT64_MAX);
    assert(kv_num_to_i64(9223372036854775808.0) == INT64_MAX);
    assert(kv_num_to_i64(-9223372036854775808.0) == INT64_MIN);
    assert(kv_num_to_i64(-3.7) == -3);
    assert(kv_num_to_int(1e20) == INT_MAX && kv_num_to_int(-1e20) == INT_MIN && kv_num_to_int(NAN) == 0);
    assert(kv_num_to_int(123.9) == 123);
    assert(kv_num_is_safe_int(5.0) && !kv_num_is_safe_int(5.5) && !kv_num_is_safe_int(1e300) &&
           !kv_num_is_safe_int(NAN) && !kv_num_is_safe_int(-INFINITY));
    assert(kv_value_to_i64(kv_double(1e300)) == INT64_MAX);
    assert(kv_value_to_int(kv_double(-1e300)) == INT_MIN);
    puts("num cast tests passed");
    return 0;
}
