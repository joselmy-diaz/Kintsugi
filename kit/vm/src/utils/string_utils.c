/**
 * @file string_utils.c
 * @brief Texto de los valores (números como en JavaScript).
 */

#include "utils/string_utils.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void kv_number_text(double n, char* out, size_t size) {
    if (!out || size == 0) return;
    if (isnan(n)) { snprintf(out, size, "NaN"); return; }
    if (isinf(n)) { snprintf(out, size, n < 0 ? "-Infinity" : "Infinity"); return; }
    // Enteros exactos (|n| < 2^53): el rango se mira antes de convertir, porque
    // convertir a int64_t un double fuera de rango es comportamiento indefinido.
    if (n > -9007199254740992.0 && n < 9007199254740992.0 && n == trunc(n)) {
        snprintf(out, size, "%lld", (long long)n);
        return;
    }
    // Menos dígitos que vuelven al mismo double (0.1 y no 0.10000000000000001).
    int digits = 1;
    for (; digits < 17; digits++) {
        snprintf(out, size, "%.*g", digits, n);
        if (strtod(out, NULL) == n) break;
    }
    snprintf(out, size, "%.*g", digits, n);
    if (!strchr(out, 'e')) return;
    // Sin notación científica: los mismos dígitos en forma decimal.
    int exponent = (int)floor(log10(fabs(n)));
    int decimals = digits - 1 - exponent;
    snprintf(out, size, "%.*f", decimals > 0 ? decimals : 0, n);
}

char* obj_to_string(KValue v) {
    char buffer[KV_NUMBER_TEXT_MAX];
    switch (kv_type(v)) {
        case TYPE_NULL:   return strdup("null");
        case TYPE_STRING: return strdup(dc_string_chars(v));
        case TYPE_NUM:
        case TYPE_NUMFL:
            // Un entero, exacto: con double se perdería lo que pasa de 2^53.
            if (kv_is_int(v)) snprintf(buffer, sizeof buffer, "%lld", (long long)kv_to_int64(v));
            else kv_number_text(kv_to_number(v), buffer, sizeof buffer);
            return strdup(buffer);
        case TYPE_ARRAY:
            snprintf(buffer, sizeof(buffer), "[Array:%u]", dc_array_len(v));
            return strdup(buffer);
        case TYPE_BOOL_T: return strdup("true");
        case TYPE_BOOL_F: return strdup("false");
        default:
            snprintf(buffer, sizeof(buffer), "[Object:type=%d]", kv_type(v));
            return strdup(buffer);
    }
}
