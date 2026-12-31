// Esperas de tiempo: el servicio de esperas (waiter.c) duerme hasta el plazo
// exacto, sin revisar antes. Y las operaciones del plugin sobre cualquier waiter.
#include "waiter_time.h"
#include "waiter_easy.h"
#include <math.h>
#include <stdlib.h>
#include "logging.h"

BEGIN_WAITER_CONTEXT(Timer)
    uint64_t deadline_ns;
    double   seconds;
END_WAITER_CONTEXT(Timer)

WAITER_CHECK(Timer) { return waiter_now_ns() >= ctx->deadline_ns; }

WAITER_COMPLETE(Timer) { return kv_double(ctx->seconds); }

WAITER_DEFAULT_CLEANUP(Timer)

KValue main_wait_start(struct VM* vm, double seconds) {
    if (!(seconds >= 0)) seconds = 0;          // negativos y NaN: ya
    if (seconds > 365.0 * 24 * 3600) seconds = 365.0 * 24 * 3600;
    TimerContext* ctx = WAITER_NEW_CONTEXT(Timer);
    if (!ctx) return KV_NULL;
    ctx->seconds = seconds;
    ctx->deadline_ns = waiter_now_ns() + (uint64_t)llround(seconds * 1e9);
    WaiterSpec spec = WAITER_SPEC(Timer, ctx, "timer");
    spec.vm = vm;
    spec.deadline_ns = ctx->deadline_ns;
    return waiter_start_spec(&spec);
}

KValue main_wait_status(KValue waiter) {
    const char* status = waiter_status(waiter);
    return status ? dc_string_new(status) : KV_NULL;
}

KValue main_wait_result(KValue waiter) { return waiter_result(waiter); }

KValue main_wait_block(KValue waiter, double timeout_seconds) {
    if (!waiter_is_waiter(waiter)) {
        dc_retain(waiter);   // como await: un valor que no es un waiter, igual
        return waiter;
    }
    int timeout_ms = timeout_seconds < 0 ? -1
                   : timeout_seconds > 2147483.0 ? 2147483647
                   : (int)llround(timeout_seconds * 1000.0);
    waiter_wait(waiter, timeout_ms);
    return waiter_result(waiter);
}

KValue main_wait_cancel(KValue waiter) {
    if (!waiter_is_waiter(waiter)) return KV_FALSE;
    return waiter_cancel(waiter) ? KV_TRUE : KV_FALSE;
}
