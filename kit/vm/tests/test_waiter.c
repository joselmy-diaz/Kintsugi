// Waiters (fase 14.5): varios hilos crean waiters en su propio heap, el hilo
// de waiters los completa y cada hilo lee el resultado compartido. También
// prueba la cancelación y el apagado con waiters pendientes. Sin fugas (ASan)
// y sin carreras (TSan).
// Servicio de esperas: plazo exacto sin gastar CPU, waiter_wait con plazo,
// descriptores (poll), await (waiter_await_begin y el gancho) y cancelar los
// de una VM.
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "waiter.h"
#include "VMInstruction.h"

#define THREADS 4
#define PER_THREAD 32

static _Atomic int g_cleanups = 0;

typedef struct { int n; int ticks; } Ctx;

static bool check(void* p) { Ctx* c = p; return ++c->ticks >= 3; }
static KValue complete(void* p) {
    Ctx* c = p;
    char buf[32];
    snprintf(buf, sizeof(buf), "r%d", c->n);
    return dc_string_new(buf);   // heap del hilo de waiters; el sistema lo comparte
}
static void cleanup(void* p) { atomic_fetch_add(&g_cleanups, 1); free(p); }

static KValue start(Ctx* c, const char* tag) {
    WaiterSpec spec = { .check = check, .complete = complete, .cleanup = cleanup, .ctx = c, .tag = tag };
    return waiter_start_spec(&spec);
}

static void* worker(void* arg) {
    int base = (int)(intptr_t)arg * PER_THREAD;
    KHeap* heap = dc_heap_create("worker");
    KHeap* prev = dc_heap_enter(heap);

    KValue ws[PER_THREAD];
    for (int i = 0; i < PER_THREAD; i++) {
        Ctx* c = calloc(1, sizeof(Ctx));
        c->n = base + i;
        ws[i] = start(c, "test");
        assert(waiter_is_waiter(ws[i]));
    }
    // Cancelar uno de cada 8 (puede que ya haya terminado: las dos cosas valen)
    for (int i = 0; i < PER_THREAD; i += 8) waiter_cancel(ws[i]);

    for (int i = 0; i < PER_THREAD; i++) {
        while (!waiter_is_done(ws[i])) usleep(100);
        KValue r = waiter_result(ws[i]);
        if (!kv_is_null(r)) {
            char want[32];
            snprintf(want, sizeof(want), "r%d", base + i);
            assert(dc_is_string(r) && strcmp(dc_string_chars(r), want) == 0);
            assert(dc_is_shared(r));
            dc_release(r);
        } else {
            assert(i % 8 == 0);   // solo los cancelados no tienen resultado
        }
        dc_release(ws[i]);
    }

    dc_heap_enter(prev);
    size_t live = dc_heap_destroy(heap);
    assert(live == 0);
    return NULL;
}

// --- Servicio de esperas -----------------------------------------------------

typedef struct { uint64_t deadline; int fd; char got[16]; } SpecCtx;
static bool deadline_check(void* p) { return waiter_now_ns() >= ((SpecCtx*)p)->deadline; }
static KValue deadline_complete(void* p) { (void)p; return kv_int(7); }
static void spec_cleanup(void* p) { free(p); }

static KValue start_deadline(VM* vm, double seconds) {
    SpecCtx* c = calloc(1, sizeof(SpecCtx));
    c->deadline = waiter_now_ns() + (uint64_t)(seconds * 1e9);
    WaiterSpec spec = { .check = deadline_check, .complete = deadline_complete,
                        .cleanup = spec_cleanup, .ctx = c, .tag = "deadline",
                        .vm = vm, .deadline_ns = c->deadline };
    return waiter_start_spec(&spec);
}

static bool fd_check(void* p) {
    SpecCtx* c = p;
    ssize_t n = read(c->fd, c->got, sizeof c->got - 1);
    return n > 0;
}
static KValue fd_complete(void* p) { return dc_string_new(((SpecCtx*)p)->got); }

static atomic_bool g_flag;
static bool flag_check(void* p) { return atomic_load((atomic_bool*)p); }
static void flag_cleanup(void* p) { (void)p; }

static double cpu_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static _Atomic int g_hook_calls = 0;
static void done_hook(VM* vm) { (void)vm; atomic_fetch_add(&g_hook_calls, 1); }

static void test_service(void) {
    // Plazo: no termina antes y esperar no gasta CPU (antes el hilo giraba).
    uint64_t t0 = waiter_now_ns();
    double cpu0 = cpu_seconds();
    KValue w = start_deadline(NULL, 0.3);
    assert(!strcmp(waiter_status(w), "pending"));
    assert(waiter_wait(w, -1));
    double waited = (double)(waiter_now_ns() - t0) / 1e9;
    double cpu = cpu_seconds() - cpu0;
    printf("plazo 0.3 s: %.3f s de reloj, %.4f s de CPU\n", waited, cpu);
    assert(waited >= 0.3 && waited < 0.5);
    assert(cpu < 0.1);
    KValue r = waiter_result(w);
    assert(kv_to_int64(r) == 7);
    dc_release(r);
    assert(!strcmp(waiter_status(w), "done"));
    dc_release(w);

    // Plazo de waiter_wait vencido; cancelar despierta a quien espera.
    w = start_deadline(NULL, 30);
    assert(!waiter_wait(w, 30));
    assert(!strcmp(waiter_status(w), "pending"));
    assert(waiter_cancel(w));
    assert(!waiter_wait(w, -1));
    assert(!strcmp(waiter_status(w), "cancelled") && kv_is_null(waiter_result(w)));
    dc_release(w);

    // Descriptor: se revisa cuando llegan datos.
    int fds[2];
    assert(pipe(fds) == 0);
    SpecCtx* fc = calloc(1, sizeof(SpecCtx));
    fc->fd = fds[0];
    WaiterSpec fspec = { .check = fd_check, .complete = fd_complete, .cleanup = spec_cleanup,
                         .ctx = fc, .tag = "pipe" };
    w = waiter_start_fd(NULL, fspec, fds[0]);
    assert(!waiter_wait(w, 50));
    assert(write(fds[1], "hola", 4) == 4);
    assert(waiter_wait(w, 2000));
    r = waiter_result(w);
    assert(dc_is_string(r) && !strcmp(dc_string_chars(r), "hola"));
    dc_release(r);
    dc_release(w);
    close(fds[0]);
    close(fds[1]);

    // Otro hilo avisa con waiter_wake: se revisa entonces, no a la vuelta siguiente.
    WaiterSpec wake = { .check = flag_check, .complete = deadline_complete, .cleanup = flag_cleanup,
                        .ctx = &g_flag, .tag = "wake" };
    w = waiter_start_wake(NULL, wake);
    assert(!waiter_wait(w, 600));   // las revisiones por su cuenta ya van muy separadas
    atomic_store(&g_flag, true);
    waiter_wake();
    assert(waiter_wait(w, 250));
    dc_release(w);

    // await: la VM queda marcada hasta que termina; el gancho la nombra.
    VM* vm = vm_alloc();
    assert(vm);
    waiter_set_done_hook(done_hook);
    w = start_deadline(vm, 0.05);
    assert(atomic_load(&vm->pending_waiters) == 1);
    assert(waiter_await_begin(w, vm));
    assert(atomic_load(&vm->awaiting) == 1);
    waiter_wait(w, -1);
    for (int i = 0; i < 200 && atomic_load(&vm->awaiting); i++) usleep(1000);
    assert(atomic_load(&vm->awaiting) == 0);
    assert(atomic_load(&g_hook_calls) >= 1);
    assert(!waiter_await_begin(w, vm));   // ya terminó: no suspende
    dc_release(w);

    // Abandonar un await: el servicio ya no escribe en la VM.
    w = start_deadline(vm, 30);
    assert(waiter_await_begin(w, vm));
    waiter_await_abandon(w, vm);
    assert(atomic_load(&vm->awaiting) == 0);

    // Cancelar los de una VM (al terminar su script).
    KValue more[3];
    for (int i = 0; i < 3; i++) more[i] = start_deadline(vm, 30);
    assert(atomic_load(&vm->pending_waiters) == 4);
    waiter_cancel_owner(vm, 2000);
    assert(atomic_load(&vm->pending_waiters) == 0);
    assert(!strcmp(waiter_status(w), "cancelled"));
    for (int i = 0; i < 3; i++) {
        assert(!strcmp(waiter_status(more[i]), "cancelled"));
        dc_release(more[i]);
    }
    dc_release(w);
    waiter_set_done_hook(NULL);
    vm_dealloc(vm);
}

int main(void) {
    dc_init();
    waiter_system_init();

    pthread_t th[THREADS];
    for (intptr_t t = 0; t < THREADS; t++) pthread_create(&th[t], NULL, worker, (void*)t);
    for (int t = 0; t < THREADS; t++) pthread_join(th[t], NULL);

    // Esperar a que el hilo de waiters suelte su referencia de cada uno
    for (int i = 0; i < 2000 && waiter_has_pending(); i++) usleep(1000);
    assert(!waiter_has_pending());
    assert(atomic_load(&g_cleanups) == THREADS * PER_THREAD);

    test_service();
    // Los cancelados los suelta el servicio en su siguiente vuelta.
    for (int i = 0; i < 2000 && waiter_has_pending(); i++) usleep(1000);
    assert(!waiter_has_pending());

    // Apagado con un waiter que nunca termina: el cleanup corre igual
    Ctx* c = calloc(1, sizeof(Ctx));
    c->ticks = -1000000;
    KValue w = start(c, "eterno");
    waiter_system_shutdown();
    assert(waiter_is_done(w) == false || kv_is_null(waiter_result(w)));
    dc_release(w);
    assert(atomic_load(&g_cleanups) == THREADS * PER_THREAD + 1);

    printf("test_waiter OK\n");
    return 0;
}
