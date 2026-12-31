// Plugin math: funciones matemáticas para los scripts.
//   math.sin(x), cos, tan, asin, acos, atan, atan2(y, x)
//   math.sqrt(x), pow(b, e), exp, log, hypot(x, y)
//   math.abs, floor, ceil, round, min(a, b...), max(a, b...), clamp(x, lo, hi)
//   math.bit_and(a, b), bit_or, bit_xor, bit_not(a), shift_left(a, n), shift_right
//   math.random()           en [0, 1)
//   math.pi()               3.141592653589793
// Los ángulos van en radianes. Un argumento que no es un número cuenta como 0.
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "kintsugi_plugin_api.h"
#include "utils/num_cast.h"

KFN_PLUGIN_NAME("math");
KFN_PLUGIN_VERSION("1.0.0");
KFN_PLUGIN_DESC("Math functions: trigonometry, powers, rounding, min/max and random numbers");

static double num(KValue args, uint32_t i) { return kv_number_or(kfn_arg(args, i), 0.0); }

#define MATH_1(name, expr, desc)                                   \
    KFN_DESC(math_##name) { return desc; }                         \
    KFN_FUN(math_##name) {                                         \
        (void)ctx; (void)self;                                     \
        double x = num(args, 0);                                   \
        return kv_double(expr);                                    \
    }

#define MATH_ROUND(name, expr, desc)                               \
    KFN_DESC(math_##name) { return desc; }                         \
    KFN_FUN(math_##name) {                                         \
        (void)ctx; (void)self;                                     \
        double x = num(args, 0);                                   \
        return kv_num_value(expr);                                 \
    }

MATH_1(sin, sin(x), "Sine of an angle in radians")
MATH_1(cos, cos(x), "Cosine of an angle in radians")
MATH_1(tan, tan(x), "Tangent of an angle in radians")
MATH_1(asin, asin(x), "Arcsine, in radians")
MATH_1(acos, acos(x), "Arccosine, in radians")
MATH_1(atan, atan(x), "Arctangent, in radians")
MATH_1(sqrt, sqrt(x), "Square root")
MATH_1(exp, exp(x), "e raised to x")
MATH_1(log, log(x), "Natural logarithm")
MATH_ROUND(abs, fabs(x), "Absolute value")
MATH_ROUND(floor, floor(x), "Largest integer not greater than x")
MATH_ROUND(ceil, ceil(x), "Smallest integer not less than x")
MATH_ROUND(round, round(x), "Nearest integer (halves away from zero)")

KFN_DESC(math_atan2) { return "Angle of the point (x, y): math.atan2(y, x), in radians"; }
KFN_FUN(math_atan2) {
    (void)ctx; (void)self;
    return kv_double(atan2(num(args, 0), num(args, 1)));
}

KFN_DESC(math_pow) { return "Base raised to the exponent: math.pow(2, 10) == 1024"; }
KFN_FUN(math_pow) {
    (void)ctx; (void)self;
    return kv_num_value(pow(num(args, 0), num(args, 1)));
}

// Bits: enteros de 32 bits con signo, como en JavaScript.
static uint32_t bits(KValue args, uint32_t i) {
    double x = trunc(num(args, i));
    if (!isfinite(x)) return 0;
    x = fmod(x, 4294967296.0);
    return (uint32_t)(int64_t)x;
}
static KValue from_bits(uint32_t x) {
    int32_t v;
    memcpy(&v, &x, sizeof v);
    return kv_int(v);
}

#define MATH_BITS(name, expr, desc)                                \
    KFN_DESC(math_##name) { return desc; }                         \
    KFN_FUN(math_##name) {                                         \
        (void)ctx; (void)self;                                     \
        uint32_t a = bits(args, 0), b = bits(args, 1);             \
        (void)b;                                                   \
        return from_bits(expr);                                    \
    }

MATH_BITS(bit_and, a & b, "Bitwise and of two 32-bit integers")
MATH_BITS(bit_or, a | b, "Bitwise or of two 32-bit integers")
MATH_BITS(bit_xor, a ^ b, "Bitwise exclusive or of two 32-bit integers")
MATH_BITS(bit_not, ~a, "Bitwise not of a 32-bit integer")
MATH_BITS(shift_left, a << (b & 31), "a shifted b bits to the left (32-bit)")
MATH_BITS(shift_right, a >> 31 ? ~(~a >> (b & 31)) : a >> (b & 31), "a shifted b bits to the right, keeping its sign")

KFN_DESC(math_hypot) { return "Length of the vector (x, y): sqrt(x*x + y*y)"; }
KFN_FUN(math_hypot) {
    (void)ctx; (void)self;
    return kv_double(hypot(num(args, 0), num(args, 1)));
}

static KValue extreme(KValue args, bool want_max) {
    uint32_t n = dc_is_array(args) ? dc_array_len(args) : 0;
    // math.max([1, 5, 3]) también vale: un solo arreglo como argumento.
    if (n == 1 && dc_is_array(dc_array_get(args, 0))) {
        args = dc_array_get(args, 0);
        n = dc_array_len(args);
    }
    if (n == 0) return KV_NULL;
    double best = num(args, 0);
    for (uint32_t i = 1; i < n; i++) {
        double x = num(args, i);
        if (want_max ? x > best : x < best) best = x;
    }
    return kv_num_value(best);
}

KFN_DESC(math_min) { return "Smallest of the arguments (or of an array); null without arguments"; }
KFN_FUN(math_min) {
    (void)ctx; (void)self;
    return extreme(args, false);
}

KFN_DESC(math_max) { return "Largest of the arguments (or of an array); null without arguments"; }
KFN_FUN(math_max) {
    (void)ctx; (void)self;
    return extreme(args, true);
}

KFN_DESC(math_clamp) { return "x limited to [lo, hi]: math.clamp(15, 0, 10) == 10"; }
KFN_FUN(math_clamp) {
    (void)ctx; (void)self;
    double x = num(args, 0), lo = num(args, 1), hi = num(args, 2);
    return kv_num_value(x < lo ? lo : (x > hi ? hi : x));
}

KFN_DESC(math_pi) { return "The number pi (3.141592653589793)"; }
KFN_FUN(math_pi) {
    (void)ctx; (void)args; (void)self;
    return kv_double(M_PI);
}

// xorshift64* con una semilla por hilo: sin candados entre workers.
static _Thread_local uint64_t random_state;

KFN_DESC(math_random) { return "Random number in [0, 1)"; }
KFN_FUN(math_random) {
    (void)ctx; (void)args; (void)self;
    if (!random_state) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        random_state = ((uint64_t)ts.tv_nsec << 20) ^ (uint64_t)ts.tv_sec ^ (uint64_t)(uintptr_t)&ts;
        if (!random_state) random_state = 0x9E3779B97F4A7C15ull;
    }
    random_state ^= random_state >> 12;
    random_state ^= random_state << 25;
    random_state ^= random_state >> 27;
    uint64_t r = random_state * 2685821657736338717ull;
    return kv_double((double)(r >> 11) * (1.0 / 9007199254740992.0));
}
