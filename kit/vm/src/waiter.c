#include "waiter.h"
#include "VMInstruction.h"
#include "logging.h"
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/eventfd.h>
#include <unistd.h>

// ============================================================================
// Estado de un waiter (memoria C compartida entre la VM y el hilo del servicio)
// ============================================================================

enum { WS_PENDING = 0, WS_DONE = 1, WS_CANCELLED = 2 };

#define WAITER_MAX_ACTIVE     2048
#define WAITER_MIN_POLL_NS    1000000ull     // 1 ms: primera revisión sin plazo
#define WAITER_DEFAULT_MAX_MS 50u            // revisión más espaciada sin plazo
#define WAITER_FD_RECHECK_MS  1000u          // con fd: revisar también cada 1 s

typedef struct WaiterState {
    _Atomic int         refs;          // objeto de la VM + servicio
    _Atomic int         status;        // WS_*
    int                 id;
    WaiterCheckFunc     check;
    WaiterCompleteFunc  complete;
    WaiterCleanupFunc   cleanup;
    void*               ctx;
    KValue              result;        // compartido; se publica con status (release)
    struct VM*          owner;         // VM dueña (pending_waiters), opcional
    _Atomic(struct VM*) awaiter;       // VM suspendida en `await` sobre este waiter
    char                tag[64];
    uint64_t            created_ns;
    // Solo los toca el hilo del servicio:
    uint64_t            deadline_ns;   // 0 = sin plazo
    uint64_t            next_ns;       // próxima revisión
    uint64_t            interval_ns;   // espera creciente sin plazo
    uint64_t            max_interval_ns;
    bool                has_fd;
    int                 fd;
    bool                check_now;     // poll dijo que hay datos o waiter_wake() (wake_check)
    bool                wake_check;
    bool                auto_await;
    struct WaiterState* next;          // cola de entrada o lista de pendientes
} WaiterState;

/** Objeto que ve la VM (TYPE_WAITER, heap de la VM). */
typedef struct {
    DcObjHeader  hdr;
    WaiterState* st;
} WaiterObj;

static void state_release(WaiterState* st) {
    if (!st) return;
    if (atomic_fetch_sub_explicit(&st->refs, 1, memory_order_acq_rel) != 1) return;
    if (st->cleanup) st->cleanup(st->ctx);   // si no se llamó ya
    dc_release(st->result);                  // compartido: release atómico
    free(st);
}

static void waiter_obj_destroy(void* obj, KValue self) {
    (void)self;
    WaiterObj* w = obj;
    state_release(w->st);
    w->st = NULL;
}

static pthread_once_t g_type_once = PTHREAD_ONCE_INIT;
static void register_waiter_type(void) {
    dc_init();
    if (!dc_type_is_registered(TYPE_WAITER))
        dc_type_register(TYPE_WAITER, sizeof(WaiterObj), waiter_obj_destroy, NULL, "waiter");
}

static WaiterState* state_of(KValue v) {
    if (kv_type(v) != TYPE_WAITER) return NULL;
    WaiterObj* w = arena_get(v);
    return w ? w->st : NULL;
}

uint64_t waiter_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// ============================================================================
// Estado global
// ============================================================================

// Cola de entrada y peticiones de cancelar por VM: las llenan las VMs y las
// vacía el hilo del servicio.
#define MAX_OWNER_CANCELS 32
static WaiterState*    g_inbox_head = NULL;
static WaiterState*    g_inbox_tail = NULL;
static struct VM*      g_owner_cancels[MAX_OWNER_CANCELS];
static int             g_owner_cancel_count = 0;
static pthread_mutex_t g_inbox_mutex = PTHREAD_MUTEX_INITIALIZER;

// Pendientes: solo los toca el hilo del servicio (y shutdown, tras el join).
static WaiterState*    g_pending = NULL;

// Avisos al servicio (eventfd) y de waiters terminados (variable de condición).
static int             g_wake_fd = -1;
static pthread_mutex_t g_done_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_done_cond;
static _Atomic(void (*)(struct VM*)) g_done_hook = NULL;

static pthread_t       g_waiter_thread;
static bool            g_thread_started = false;
static _Atomic int     g_running = 0;
static pthread_mutex_t g_init_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t  g_cond_once = PTHREAD_ONCE_INIT;

static _Atomic int      g_completed_total = 0;
static _Atomic int      g_next_id = 1;
static _Atomic int      g_active_count = 0;
static _Atomic uint64_t g_wait_ns_total = 0;

static void init_cond(void) {
    // La espera con plazo de waiter_wait usa el reloj monotónico.
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_done_cond, &attr);
    pthread_condattr_destroy(&attr);
}

void waiter_wake(void) {
    int fd = g_wake_fd;
    if (fd < 0) return;
    uint64_t one = 1;
    ssize_t r = write(fd, &one, sizeof one);
    (void)r;   // EAGAIN: el contador ya está alto, el servicio despertará igual
}

void waiter_set_done_hook(void (*hook)(struct VM* vm)) {
    atomic_store(&g_done_hook, hook);
}

// Avisa de que un waiter terminó: a quien espera con waiter_wait, a la VM
// suspendida en `await` y al gancho (scheduler).
// Todo con g_done_mutex puesto: waiter_await_abandon (VM que se destruye
// mientras espera) toma el mismo candado, así que la VM sigue viva mientras
// se le escribe. Orden de candados: g_done_mutex y después el del gancho.
static void notify_done(WaiterState* st) {
    pthread_mutex_lock(&g_done_mutex);
    struct VM* awaiter = atomic_exchange(&st->awaiter, NULL);
    if (awaiter) atomic_store(&awaiter->awaiting, 0);
    pthread_cond_broadcast(&g_done_cond);
    void (*hook)(struct VM*) = atomic_load(&g_done_hook);
    struct VM* vm = awaiter ? awaiter : st->owner;
    if (hook && vm) hook(vm);
    pthread_mutex_unlock(&g_done_mutex);
}

// ============================================================================
// Inicialización y finalización
// ============================================================================

static void* waiter_thread_loop(void* arg);

void waiter_system_init(void) {
    pthread_once(&g_type_once, register_waiter_type);
    pthread_once(&g_cond_once, init_cond);
    pthread_mutex_lock(&g_init_mutex);
    if (!atomic_load(&g_running)) {
        if (g_wake_fd < 0) g_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        atomic_store(&g_running, 1);
        if (pthread_create(&g_waiter_thread, NULL, waiter_thread_loop, NULL) == 0) {
            g_thread_started = true;
            LOG_INFO("Waiter service started");
        } else {
            LOG_ERROR("Could not start the waiter thread");
            atomic_store(&g_running, 0);
        }
    }
    pthread_mutex_unlock(&g_init_mutex);
}

/** Termina un waiter: cleanup, lo saca de la cuenta, avisa y suelta la
 *  referencia del servicio. */
static void finish(WaiterState* st) {
    if (st->cleanup) {
        st->cleanup(st->ctx);
        st->cleanup = NULL;
        st->ctx = NULL;
    }
    if (st->owner) vm_clear_wait_state((VM*)st->owner);
    atomic_fetch_add(&g_completed_total, 1);
    atomic_fetch_add(&g_wait_ns_total, waiter_now_ns() - st->created_ns);
    atomic_fetch_sub(&g_active_count, 1);
    notify_done(st);
    state_release(st);
}

static void drop_list(WaiterState* s) {
    while (s) {
        WaiterState* next = s->next;
        s->next = NULL;
        int expected = WS_PENDING;
        atomic_compare_exchange_strong(&s->status, &expected, WS_CANCELLED);
        finish(s);
        s = next;
    }
}

void waiter_system_shutdown(void) {
    pthread_mutex_lock(&g_init_mutex);
    if (!atomic_load(&g_running)) {
        pthread_mutex_unlock(&g_init_mutex);
        return;
    }
    LOG_INFO("Shutting down the waiter service...");
    atomic_store(&g_running, 0);
    waiter_wake();
    if (g_thread_started) {
        pthread_join(g_waiter_thread, NULL);
        g_thread_started = false;
    }

    pthread_mutex_lock(&g_inbox_mutex);
    WaiterState* inbox = g_inbox_head;
    g_inbox_head = g_inbox_tail = NULL;
    g_owner_cancel_count = 0;
    pthread_mutex_unlock(&g_inbox_mutex);
    drop_list(inbox);

    drop_list(g_pending);   // el hilo ya terminó
    g_pending = NULL;

    pthread_mutex_unlock(&g_init_mutex);
    LOG_INFO("Waiter service stopped");
}

// ============================================================================
// Registro
// ============================================================================

KValue waiter_start_spec(const WaiterSpec* spec) {
    if (!spec || !spec->check || !spec->complete) {
        if (spec && spec->cleanup) spec->cleanup(spec->ctx);
        return KV_NULL;
    }
    if (atomic_load(&g_active_count) >= WAITER_MAX_ACTIVE) {
        LOG_ERROR("Active waiter limit reached: %d", WAITER_MAX_ACTIVE);
        if (spec->cleanup) spec->cleanup(spec->ctx);
        return KV_NULL;
    }
    waiter_system_init();

    WaiterState* st = calloc(1, sizeof(WaiterState));
    if (!st) {
        if (spec->cleanup) spec->cleanup(spec->ctx);
        return KV_NULL;
    }
    WaiterObj* obj;
    KValue handle = arena_alloc(TYPE_WAITER, (void**)&obj);
    if (kv_is_null(handle)) {
        free(st);
        if (spec->cleanup) spec->cleanup(spec->ctx);
        return KV_NULL;
    }

    st->id = atomic_fetch_add(&g_next_id, 1);
    atomic_init(&st->refs, 2);             // objeto de la VM + servicio
    atomic_init(&st->status, WS_PENDING);
    atomic_init(&st->awaiter, NULL);
    st->check = spec->check;
    st->complete = spec->complete;
    st->cleanup = spec->cleanup;
    st->ctx = spec->ctx;
    st->result = KV_NULL;
    st->owner = spec->vm;
    st->created_ns = waiter_now_ns();
    st->deadline_ns = spec->deadline_ns;
    // Primera revisión: en el plazo, o ya (sin plazo).
    st->next_ns = spec->deadline_ns ? spec->deadline_ns : st->created_ns;
    st->interval_ns = WAITER_MIN_POLL_NS;
    st->max_interval_ns = (uint64_t)(spec->max_poll_ms ? spec->max_poll_ms : WAITER_DEFAULT_MAX_MS) * 1000000ull;
    st->has_fd = spec->has_fd && spec->fd >= 0;
    st->fd = spec->fd;
    st->wake_check = spec->wake_check;
    st->auto_await = spec->auto_await;
    if (st->has_fd && st->max_interval_ns < (uint64_t)WAITER_FD_RECHECK_MS * 1000000ull)
        st->max_interval_ns = (uint64_t)WAITER_FD_RECHECK_MS * 1000000ull;
    snprintf(st->tag, sizeof(st->tag), "[%d] %s", st->id, spec->tag ? spec->tag : "unnamed");
    obj->st = st;

    if (spec->vm) atomic_fetch_add(&((VM*)spec->vm)->pending_waiters, 1);
    atomic_fetch_add(&g_active_count, 1);

    pthread_mutex_lock(&g_inbox_mutex);
    if (g_inbox_tail) g_inbox_tail->next = st; else g_inbox_head = st;
    g_inbox_tail = st;
    pthread_mutex_unlock(&g_inbox_mutex);
    waiter_wake();

    return handle;
}

// ============================================================================
// Consultas
// ============================================================================

bool waiter_is_waiter(KValue v) { return state_of(v) != NULL; }

bool waiter_is_auto(KValue v) {
    WaiterState* st = state_of(v);
    return st && st->auto_await;
}

bool waiter_is_done(KValue waiter) {
    WaiterState* st = state_of(waiter);
    return st && atomic_load_explicit(&st->status, memory_order_acquire) != WS_PENDING;
}

const char* waiter_status(KValue waiter) {
    WaiterState* st = state_of(waiter);
    if (!st) return NULL;
    switch (atomic_load_explicit(&st->status, memory_order_acquire)) {
        case WS_DONE:      return "done";
        case WS_CANCELLED: return "cancelled";
        default:           return "pending";
    }
}

KValue waiter_result(KValue waiter) {
    WaiterState* st = state_of(waiter);
    if (!st || atomic_load_explicit(&st->status, memory_order_acquire) != WS_DONE) return KV_NULL;
    KValue r = st->result;   // publicado antes de WS_DONE
    dc_retain(r);
    return r;
}

bool waiter_cancel(KValue waiter) {
    WaiterState* st = state_of(waiter);
    if (!st) return false;
    int expected = WS_PENDING;
    bool ok = atomic_compare_exchange_strong(&st->status, &expected, WS_CANCELLED);
    if (ok) waiter_wake();   // el servicio lo suelta y avisa a quien espera
    return ok;
}

bool waiter_wait(KValue waiter, int timeout_ms) {
    WaiterState* st = state_of(waiter);
    if (!st) return false;
    struct timespec until;
    if (timeout_ms >= 0) {
        clock_gettime(CLOCK_MONOTONIC, &until);
        until.tv_sec += timeout_ms / 1000;
        until.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    }
    pthread_once(&g_cond_once, init_cond);
    pthread_mutex_lock(&g_done_mutex);
    // notify_done cambia el estado antes de tomar el candado para avisar:
    // mirarlo con el candado puesto no pierde el aviso.
    while (atomic_load_explicit(&st->status, memory_order_acquire) == WS_PENDING &&
           atomic_load(&g_running)) {
        int r = timeout_ms >= 0 ? pthread_cond_timedwait(&g_done_cond, &g_done_mutex, &until)
                                : pthread_cond_wait(&g_done_cond, &g_done_mutex);
        if (r == ETIMEDOUT) break;
    }
    pthread_mutex_unlock(&g_done_mutex);
    return atomic_load_explicit(&st->status, memory_order_acquire) == WS_DONE;
}

bool waiter_await_begin(KValue waiter, struct VM* vm) {
    WaiterState* st = state_of(waiter);
    if (!st || !vm) return false;
    if (atomic_load_explicit(&st->status, memory_order_acquire) != WS_PENDING) return false;
    atomic_store(&vm->awaiting, 1);
    atomic_store(&st->awaiter, vm);
    // Pudo terminar entre la comprobación y el registro: si el servicio ya
    // pasó por notify_done, nadie pondría awaiting a 0.
    if (atomic_load_explicit(&st->status, memory_order_acquire) != WS_PENDING) {
        atomic_exchange(&st->awaiter, NULL);
        atomic_store(&vm->awaiting, 0);
        return false;
    }
    return true;
}

void waiter_await_abandon(KValue waiter, struct VM* vm) {
    WaiterState* st = state_of(waiter);
    if (!st || !vm) return;
    pthread_once(&g_cond_once, init_cond);
    pthread_mutex_lock(&g_done_mutex);
    struct VM* expected = vm;
    atomic_compare_exchange_strong(&st->awaiter, &expected, NULL);
    atomic_store(&vm->awaiting, 0);
    pthread_mutex_unlock(&g_done_mutex);
}

void waiter_cancel_owner(struct VM* vm, int timeout_ms) {
    if (!vm || atomic_load(&vm->pending_waiters) == 0 || !atomic_load(&g_running)) return;
    pthread_mutex_lock(&g_inbox_mutex);
    bool queued = g_owner_cancel_count < MAX_OWNER_CANCELS;
    if (queued) g_owner_cancels[g_owner_cancel_count++] = vm;
    pthread_mutex_unlock(&g_inbox_mutex);
    if (!queued) return;
    waiter_wake();
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += timeout_ms / 1000;
    until.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&g_done_mutex);
    while (atomic_load(&vm->pending_waiters) > 0 && atomic_load(&g_running)) {
        if (pthread_cond_timedwait(&g_done_cond, &g_done_mutex, &until) == ETIMEDOUT) break;
    }
    pthread_mutex_unlock(&g_done_mutex);
}

bool waiter_has_pending(void) { return atomic_load(&g_active_count) > 0; }

WaiterStats waiter_get_stats(void) {
    WaiterStats stats = {0};
    stats.active_count = atomic_load(&g_active_count);
    stats.completed_total = atomic_load(&g_completed_total);
    stats.memory_used = (size_t)stats.active_count * sizeof(WaiterState);
    if (stats.completed_total > 0)
        stats.avg_wait_time = (double)atomic_load(&g_wait_ns_total) / 1e9 / stats.completed_total;
    return stats;
}

// ============================================================================
// Hilo del servicio
// ============================================================================

// Revisa un waiter. true si terminó (con resultado o cancelado).
static bool run_check(WaiterState* st, uint64_t now) {
    if (atomic_load_explicit(&st->status, memory_order_acquire) == WS_CANCELLED) return true;
    bool due = st->check_now || now >= st->next_ns;
    st->check_now = false;
    if (!due) return false;
    if (st->check(st->ctx)) {
        KValue local = st->complete(st->ctx);   // heap de este hilo
        st->result = dc_share(local);           // copia que cualquier VM puede leer
        dc_release(local);
        int expected = WS_PENDING;
        if (!atomic_compare_exchange_strong_explicit(&st->status, &expected, WS_DONE,
                                                     memory_order_acq_rel,
                                                     memory_order_acquire)) {
            // Se canceló mientras terminaba: el resultado no se publica
            dc_release(st->result);
            st->result = KV_NULL;
        }
        return true;
    }
    // Aún no: la próxima revisión. Antes del plazo no hace falta mirar; sin
    // plazo, cada vez más espaciado (1 ms, 2 ms, 4 ms... hasta el máximo).
    if (st->deadline_ns && now < st->deadline_ns) {
        st->next_ns = st->deadline_ns;
    } else {
        st->next_ns = now + st->interval_ns;
        st->interval_ns *= 2;
        if (st->interval_ns > st->max_interval_ns) st->interval_ns = st->max_interval_ns;
    }
    return false;
}

static void* waiter_thread_loop(void* arg) {
    (void)arg;
    struct pollfd* pfds = NULL;
    WaiterState**  pfd_owner = NULL;
    size_t         pfd_cap = 0;
    bool           woken = false;   // hubo un aviso (waiter_wake o entrada nueva)

    while (atomic_load(&g_running)) {
        // 1. Waiters nuevos y peticiones de cancelar por VM
        struct VM* cancels[MAX_OWNER_CANCELS];
        pthread_mutex_lock(&g_inbox_mutex);
        WaiterState* in = g_inbox_head;
        g_inbox_head = g_inbox_tail = NULL;
        int ncancel = g_owner_cancel_count;
        memcpy(cancels, g_owner_cancels, (size_t)ncancel * sizeof cancels[0]);
        g_owner_cancel_count = 0;
        pthread_mutex_unlock(&g_inbox_mutex);
        while (in) {
            WaiterState* next = in->next;
            in->next = g_pending;
            g_pending = in;
            in = next;
        }
        for (int c = 0; c < ncancel; c++) {
            for (WaiterState* st = g_pending; st; st = st->next) {
                if (st->owner != cancels[c]) continue;
                int expected = WS_PENDING;
                atomic_compare_exchange_strong(&st->status, &expected, WS_CANCELLED);
            }
        }

        // 2. Revisar los que tocan; calcular cuándo volver a mirar
        uint64_t now = waiter_now_ns();
        uint64_t wake_at = UINT64_MAX;
        size_t nfds = 1;
        WaiterState** link = &g_pending;
        while (*link) {
            WaiterState* st = *link;
            if (woken && st->wake_check) st->check_now = true;
            if (run_check(st, now)) {
                *link = st->next;
                st->next = NULL;
                finish(st);
                continue;
            }
            if (st->next_ns < wake_at) wake_at = st->next_ns;
            if (st->has_fd) nfds++;
            link = &st->next;
        }
        woken = false;

        // 3. Dormir hasta el próximo plazo, un descriptor con datos o un aviso
        if (nfds > pfd_cap) {
            size_t cap = nfds * 2;
            struct pollfd* np = realloc(pfds, cap * sizeof *np);
            if (np) pfds = np;
            WaiterState** no = np ? realloc(pfd_owner, cap * sizeof *no) : NULL;
            if (no) pfd_owner = no;
            if (np && no) pfd_cap = cap;
        }
        size_t n = 0;
        if (pfd_cap >= 1) {
            pfds[n] = (struct pollfd){ .fd = g_wake_fd, .events = POLLIN };
            pfd_owner[n++] = NULL;
            for (WaiterState* st = g_pending; st && n < pfd_cap; st = st->next) {
                if (!st->has_fd) continue;
                pfds[n] = (struct pollfd){ .fd = st->fd, .events = POLLIN };
                pfd_owner[n++] = st;
            }
        }
        int timeout_ms = -1;
        now = waiter_now_ns();
        if (wake_at != UINT64_MAX) {
            uint64_t left = wake_at > now ? wake_at - now : 0;
            timeout_ms = (int)((left + 999999ull) / 1000000ull);   // redondeo hacia arriba
        }
        if (n == 0) {
            // Sin memoria para pollfd: dormir un poco y reintentar
            struct timespec pause = {0, 1000000L};
            nanosleep(&pause, NULL);
            continue;
        }
        int ready = poll(pfds, n, timeout_ms);
        if (ready > 0) {
            if (pfds[0].revents & POLLIN) {
                uint64_t value;
                ssize_t r = read(g_wake_fd, &value, sizeof value);
                (void)r;
                woken = true;
            }
            for (size_t i = 1; i < n; i++)
                if (pfds[i].revents) pfd_owner[i]->check_now = true;
        }
    }
    free(pfds);
    free(pfd_owner);
    return NULL;
}
