/**
 * @file string_utils.h
 * @brief Texto de los valores: números como en JavaScript y conversión a string.
 */

#ifndef STRING_UTILS_H
#define STRING_UTILS_H

#include <stddef.h>
#include "DataCore.h"

/** Tamaño de búfer suficiente para cualquier número (sin notación científica). */
#define KV_NUMBER_TEXT_MAX 400

/**
 * @brief Texto de un número como en JavaScript, pero sin notación científica:
 *        124999875000, 0.5, 0.1 (no 0.10000000000000001), 0.0000001,
 *        100000000000000000000, NaN, Infinity.
 * @param out  Búfer de salida (KV_NUMBER_TEXT_MAX basta siempre).
 */
void kv_number_text(double n, char* out, size_t size);

/**
 * @brief Convierte un valor a su representación en string
 * @return String recién asignado (debe liberarse con free()); "null" para null
 */
char* obj_to_string(KValue v);

#endif // STRING_UTILS_H
