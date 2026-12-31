#ifndef KINTSUGI_NUM_CAST_H
#define KINTSUGI_NUM_CAST_H

// Convertir un double a entero sin comportamiento indefinido. En C,
// (int64_t)d con d fuera de rango (1e300, inf) o NaN es UB: hoy en x86 da un
// valor raro, pero el compilador puede quitar las comprobaciones que vienen
// después. Aquí NaN da 0 y lo que no cabe se queda en el mínimo o el máximo
// (docs/implementation/seguridad-memoria.md, hallazgo 3).

#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include "DataCore.h"

// 2^63 es exacto en double; INT64_MAX no (se redondea a 2^63).
#define KV_NUM_I64_LIMIT 9223372036854775808.0

static inline int64_t kv_num_to_i64(double d) {
    if (d != d) return 0;                              // NaN
    if (d >= KV_NUM_I64_LIMIT) return INT64_MAX;
    if (d < -KV_NUM_I64_LIMIT) return INT64_MIN;
    return (int64_t)d;
}

static inline int kv_num_to_int(double d) {
    if (d != d) return 0;
    if (d >= (double)INT_MAX) return INT_MAX;
    if (d <= (double)INT_MIN) return INT_MIN;
    return (int)d;
}

static inline long kv_num_to_long(double d) {
    return (long)kv_num_to_i64(d);   // long es de 64 bits en las plataformas de Kintsugi
}

// ¿d es un entero que cabe en un double sin perder precisión (|d| < 2^53)?
static inline bool kv_num_is_safe_int(double d) {
    return d > -9007199254740992.0 && d < 9007199254740992.0 && d == (double)(int64_t)d;
}

// Un número de la VM como los del lenguaje: entero si no tiene decimales (3, no 3.0).
static inline KValue kv_num_value(double d) {
    return kv_num_is_safe_int(d) ? kv_int((int64_t)d) : kv_double(d);
}

// El número que hay en `v`, o `fallback` si no es un número.
static inline double kv_number_or(KValue v, double fallback) {
    return kv_is_number(v) ? kv_to_number(v) : fallback;
}

// Un valor de la VM como entero (0 si no es un número).
static inline int64_t kv_value_to_i64(KValue v) { return kv_to_int64(v); }   // DataCore ya satura
static inline int kv_value_to_int(KValue v) { return kv_num_to_int(kv_to_number(v)); }

#endif
