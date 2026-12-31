// Aritmética y comparaciones de la VM sobre KValue (fase 14).
// Los números son inmediatos: no se crea ningún objeto por operación.
#include "./VMInstruction.h"
#include "logging.h"
#include "DataCore.h"

KValue vm_math(KValue a, KValue b, int op) {
    if (!kv_is_number(a) || !kv_is_number(b)) {
        SCRIPT_ERROR("Arithmetic on types %u and %u", kv_type(a), kv_type(b));
        return KV_NULL;
    }
    bool ints = kv_is_int(a) && kv_is_int(b);
    if (ints) {
        int64_t x = kv_to_int64(a), y = kv_to_int64(b), r;
        switch (op) {
            case OP_ADD: if (__builtin_add_overflow(x, y, &r)) return kv_double((double)x + (double)y); return kv_int(r);
            case OP_SUB: if (__builtin_sub_overflow(x, y, &r)) return kv_double((double)x - (double)y); return kv_int(r);
            case OP_MUL: if (__builtin_mul_overflow(x, y, &r)) return kv_double((double)x * (double)y); return kv_int(r);
            case OP_DIV:
                if (y == 0) { SCRIPT_ERROR("Division by zero"); return KV_NULL; }
                if (x == INT64_MIN && y == -1) return kv_double(-(double)INT64_MIN);
                // Como en JavaScript: 8 / 4 == 2 (entero) y 7 / 4 == 1.75.
                if (x % y == 0) return kv_int(x / y);
                return kv_double((double)x / (double)y);
            default: break;
        }
    } else {
        double x = kv_to_number(a), y = kv_to_number(b);
        switch (op) {
            case OP_ADD: return kv_double(x + y);
            case OP_SUB: return kv_double(x - y);
            case OP_MUL: return kv_double(x * y);
            case OP_DIV:
                if (y == 0) { SCRIPT_ERROR("Division by zero"); return KV_NULL; }
                return kv_double(x / y);
            default: break;
        }
    }
    LOG_ERROR("Unknown operation");
    return KV_NULL;
}
