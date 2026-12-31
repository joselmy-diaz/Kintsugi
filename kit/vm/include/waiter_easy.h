#ifndef WAITER_EASY_H
#define WAITER_EASY_H

/**
 * @file waiter_easy.h
 * @brief Macros para escribir waiters con poco código.
 *
 *   BEGIN_WAITER_CONTEXT(Timer)
 *       int segundos;
 *   END_WAITER_CONTEXT(Timer)
 *
 *   WAITER_CHECK(Timer)    { return listo(ctx); }          // hilo de waiters
 *   WAITER_COMPLETE(Timer) { return dc_string_new("ok"); } // referencia nueva
 *   WAITER_DEFAULT_CLEANUP(Timer)                           // o WAITER_CLEANUP(Timer) { ... }
 *
 *   TimerContext* ctx = WAITER_NEW_CONTEXT(Timer);
 *   ctx->segundos = 3;
 *   WaiterSpec spec = WAITER_SPEC(Timer, ctx, "timer");
 *   spec.vm = vm;                                           // VM dueña
 *   spec.deadline_ns = waiter_now_ns() + 3000000000ull;     // no se revisa antes
 *   KValue w = waiter_start_spec(&spec);
 *
 * Si avisa otro hilo (waiter_wake) o un descriptor, en una línea:
 *
 *   KValue w = waiter_start_wake(vm, WAITER_SPEC(Timer, ctx, "timer"));
 *   KValue w = waiter_start_fd(vm, WAITER_SPEC(Timer, ctx, "timer"), fd);
 *
 * El contexto pasa a ser del waiter en cuanto se llama a waiter_start_* (aunque
 * falle): el cleanup lo libera.
 */

#include <stdlib.h>
#include "waiter.h"

#define BEGIN_WAITER_CONTEXT(name) \
    typedef struct name##Context { \
        bool _is_ready; \
        bool _has_error;

#define END_WAITER_CONTEXT(name) \
    } name##Context;

#define WAITER_CHECK(name) \
    static bool name##_check_impl(name##Context* ctx); \
    static bool name##_check_wrapper(void* p) { \
        return p ? name##_check_impl((name##Context*)p) : false; \
    } \
    static bool name##_check_impl(name##Context* ctx)

#define WAITER_COMPLETE(name) \
    static KValue name##_complete_impl(name##Context* ctx); \
    static KValue name##_complete_wrapper(void* p) { \
        return p ? name##_complete_impl((name##Context*)p) : KV_NULL; \
    } \
    static KValue name##_complete_impl(name##Context* ctx)

#define WAITER_CLEANUP(name) \
    static void name##_cleanup_impl(name##Context* ctx); \
    static void name##_cleanup_wrapper(void* p) { \
        if (p) { \
            name##_cleanup_impl((name##Context*)p); \
            free(p); \
        } \
    } \
    static void name##_cleanup_impl(name##Context* ctx)

#define WAITER_DEFAULT_CLEANUP(name) \
    static void name##_cleanup_wrapper(void* p) { free(p); }

#define WAITER_NEW_CONTEXT(name) ((name##Context*)calloc(1, sizeof(name##Context)))

/** WaiterSpec con las funciones de `name` (completar vm, deadline_ns, fd...). */
#define WAITER_SPEC(name, context, label) \
    ((WaiterSpec){ .check = name##_check_wrapper, .complete = name##_complete_wrapper, \
                   .cleanup = name##_cleanup_wrapper, .ctx = (context), .tag = (label) })

#define WAITER_SET_READY(ctx)  ((ctx)->_is_ready = true)
#define WAITER_SET_ERROR(ctx)  ((ctx)->_has_error = true)
#define WAITER_IS_READY(ctx)   ((ctx)->_is_ready)
#define WAITER_HAS_ERROR(ctx)  ((ctx)->_has_error)

#endif // WAITER_EASY_H
