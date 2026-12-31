// Plugin parallel: funciones del script en otros núcleos, sin otro proceso.
//   parallel.map(lista, fn)   espera con [fn(x, i)...] (cada elemento en el primer núcleo libre)
//   parallel.run(fn, [args])  espera con fn(args...)
//   parallel.cores()          cuántos hilos trabajan
//
// Cada hilo del grupo tiene su heap y una VM propia con una copia del
// programa del script (el bytecode serializado una vez; las cachés del
// ejecutor y del JIT son de cada VM). La función se busca en esa copia por su
// posición en la tabla de funciones; los argumentos, lo que captura un
// closure y las variables globales que son datos (números, textos, arreglos y
// objetos) llegan compartidos y congelados (dc_share): se leen, y lo que el
// trabajo cambie no vuelve al script. El resultado vuelve igual y la VM que
// espera recibe una copia suya (vm_local_copy). Las nativas (fs, math...)
// están en root, que es de todos.
//
// Dentro de un trabajo, parallel.* se ejecuta en el mismo hilo (si esperara
// a otros hilos del grupo, podría quedarse sin ninguno libre). No vale en el
// demonio: una VM del grupo no lleva los permisos del script.
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "VMInstruction.h"
#include "bytecode.h"
#include "waiter_easy.h"
#include "shared.h"
#include "arena.h"
#include "logging.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

KFN_PLUGIN_NAME("parallel");
KFN_PLUGIN_VERSION("1.0.0");
KFN_PLUGIN_DESC("Run functions of the script on other cores");

// ---------------------------------------------------------------------------
// El programa (serializado una vez por VM y programa)
// ---------------------------------------------------------------------------

typedef struct {
    _Atomic int refs;
    uint8_t* data;
    size_t len;
    char* filename;
} Image;

static void image_release(Image* image) {
    if (!image || atomic_fetch_sub(&image->refs, 1) != 1) return;
    free(image->data);
    free(image->filename);
    free(image);
}

static pthread_mutex_t image_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    const struct VM* vm;
    const BcStruct* bc;
    size_t length;
    Image* image;
} image_cache;

// El programa de la VM (con una referencia nueva).
static Image* image_of(struct VM* vm) {
    BcStruct* bc = vm->bytecode;
    if (!bc || !bc->buffer) return NULL;
    pthread_mutex_lock(&image_lock);
    Image* image = NULL;
    if (image_cache.image && image_cache.vm == vm && image_cache.bc == bc && image_cache.length == bc->buffer->head) {
        image = image_cache.image;
        atomic_fetch_add(&image->refs, 1);
    }
    pthread_mutex_unlock(&image_lock);
    if (image) return image;

    image = calloc(1, sizeof *image);
    if (!image || !serializeBcMemory(bc, &image->data, &image->len)) {
        free(image);
        return NULL;
    }
    image->filename = strdup(bc->filename ? bc->filename : "parallel");
    atomic_init(&image->refs, 2);   // la de la caché y la del que llama
    pthread_mutex_lock(&image_lock);
    Image* old = image_cache.image;
    image_cache.vm = vm;
    image_cache.bc = bc;
    image_cache.length = bc->buffer->head;
    image_cache.image = image;
    pthread_mutex_unlock(&image_lock);
    image_release(old);
    return image;
}

// ---------------------------------------------------------------------------
// Un trabajo: la función, sus datos y un resultado por elemento
// ---------------------------------------------------------------------------

typedef struct {
    _Atomic int refs;            // la espera y cada hilo que lo lleva
    _Atomic bool cancelled;
    _Atomic bool done;
    _Atomic uint32_t next;       // siguiente elemento
    _Atomic uint32_t remaining;  // elementos sin terminar
    Image* image;
    uint32_t fn_index;           // en la tabla de funciones del programa
    KValue env;                  // __env del closure (compartido) o KV_NULL
    KValue globals;              // las globales que son datos (compartido)
    KValue items;                // map: la lista (compartida)
    KValue args;                 // run: los argumentos (compartidos)
    bool map;
    uint32_t count;
    KValue* results;             // compartidos
} Batch;

static void batch_release(Batch* b) {
    if (!b || atomic_fetch_sub(&b->refs, 1) != 1) return;
    image_release(b->image);
    dc_release(b->env);
    dc_release(b->globals);
    dc_release(b->items);
    dc_release(b->args);
    for (uint32_t i = 0; b->results && i < b->count; i++) dc_release(b->results[i]);
    free(b->results);
    free(b);
}

// ---------------------------------------------------------------------------
// La VM de cada hilo (se queda mientras el programa sea el mismo)
// ---------------------------------------------------------------------------

typedef struct {
    struct VM* vm;
    Image* image;
} WorkerVm;

static void worker_vm_drop(WorkerVm* w) {
    if (w->vm) vm_destroy(w->vm);   // también su copia del programa
    image_release(w->image);
    *w = (WorkerVm){ 0 };
}

// Una VM con el programa (solo su tabla de funciones: el código de arriba no se ejecuta).
static bool worker_vm_ready(WorkerVm* w, Image* image) {
    if (w->vm && w->image == image) return true;
    worker_vm_drop(w);
    BcStruct* bc = deserializeBcMemory(image->data, image->len, image->filename);
    if (!bc) return false;
    struct VM* vm = vm_create_detached("parallel");
    if (!vm) {
        freeBcStruct(bc);
        return false;
    }
    vm->bytecode = bc;
    vm->running = true;
    vm->pc = 0;
    if (bc->buffer->head < 1 || (uint8_t)bc->buffer->buffer[0] != OP_FUNCTIONS) {
        vm_destroy(vm);
        return false;
    }
    struct VM* before = kvm_current_swap(vm);
    vm_execute_run(vm, 1, SIZE_MAX, VM_NO_DEPTH);   // OP_FUNCTIONS
    kvm_current_swap(before);
    w->vm = vm;
    w->image = image;
    atomic_fetch_add(&image->refs, 1);
    return true;
}

static bool put_global(const char* key, KValue value, void* ud) {
    struct VM* vm = ud;
    // Las funciones con nombre ya las puso OP_FUNCTIONS (son las de esta VM).
    KValue current = dc_dict_get(vm->globals, key);
    if (kv_type(current) != TYPE_USER_FUNCTION) dc_dict_put(vm->globals, key, value);
    return true;
}

// Los trabajos en marcha y la VM que los lleva: para cortarlos al cancelar o
// al cerrar el programa sin esperar a que acaben.
typedef struct Running {
    Batch* batch;
    struct VM* vm;
    struct Running* next;
} Running;

static pthread_mutex_t running_lock = PTHREAD_MUTEX_INITIALIZER;
static Running* running;
static bool closing;   // el programa se cierra: lo que empiece se corta ya

static void running_add(Running* r) {
    pthread_mutex_lock(&running_lock);
    r->next = running;
    running = r;
    if (closing || atomic_load(&r->batch->cancelled)) atomic_store(&r->vm->stop_requested, true);
    pthread_mutex_unlock(&running_lock);
}

static void running_remove(Running* r) {
    pthread_mutex_lock(&running_lock);
    for (Running** p = &running; *p; p = &(*p)->next) {
        if (*p != r) continue;
        *p = r->next;
        break;
    }
    atomic_store(&r->vm->stop_requested, false);   // la VM sirve para el siguiente
    pthread_mutex_unlock(&running_lock);
}

// Corta los de un trabajo, o todos (NULL, al cerrar).
static void running_stop(const Batch* batch) {
    pthread_mutex_lock(&running_lock);
    if (!batch) closing = true;
    for (Running* r = running; r; r = r->next) {
        if (!batch || r->batch == batch) atomic_store(&r->vm->stop_requested, true);
    }
    pthread_mutex_unlock(&running_lock);
}

// Lleva elementos del trabajo hasta que no quede ninguno.
static void batch_work(Batch* b, WorkerVm* w) {
    bool ready = !atomic_load(&b->cancelled) && worker_vm_ready(w, b->image) &&
                 b->fn_index < w->vm->function_count;
    KValue fn = KV_NULL;
    int params = 0;
    if (ready) {
        dc_dict_foreach(b->globals, put_global, w->vm);
        fn = w->vm->functions[b->fn_index];
        DcUserFunction* user = arena_get_unchecked(fn);
        params = user ? user->param_count : 0;
        dc_retain(fn);
        if (!kv_is_null(b->env)) {
            KValue closure = dc_tree_new();
            dc_dict_put(closure, "__call", fn);
            dc_dict_put(closure, "__env", b->env);
            dc_release(fn);
            fn = closure;
        }
    }
    struct VM* before = ready ? kvm_current_swap(w->vm) : NULL;
    Running mark = { .batch = b, .vm = w->vm };
    if (ready) running_add(&mark);
    for (;;) {
        uint32_t i = atomic_fetch_add(&b->next, 1);
        if (i >= b->count) break;
        if (ready && !atomic_load(&b->cancelled)) {
            KValue result;
            if (b->map) {
                KValue argv[2] = { dc_array_get(b->items, i), kv_int(i) };
                result = vm_call(w->vm, fn, argv, params >= 2 ? 2 : 1);
            } else {
                uint32_t argc = dc_is_array(b->args) ? dc_array_len(b->args) : 0;
                KValue argv[argc ? argc : 1];
                for (uint32_t k = 0; k < argc; k++) argv[k] = dc_array_get(b->args, k);
                result = vm_call(w->vm, fn, argv, argc);
            }
            b->results[i] = dc_share(result);
            dc_release(result);
        }
        if (atomic_fetch_sub(&b->remaining, 1) == 1) {
            atomic_store(&b->done, true);
            waiter_wake();
        }
    }
    if (ready) {
        running_remove(&mark);
        kvm_current_swap(before);
    }
    dc_release(fn);
    // Tras exit() dentro del trabajo la VM no vuelve a ejecutar nada: otra nueva.
    if (w->vm && w->vm->exit_requested) worker_vm_drop(w);
}

// ---------------------------------------------------------------------------
// El grupo de hilos
// ---------------------------------------------------------------------------

typedef struct Ticket {
    Batch* batch;
    struct Ticket* next;
} Ticket;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t* threads;
    size_t count;
    bool started, stopping;
    Ticket *head, *tail;
} pool = { .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };

static _Thread_local bool in_worker;

static void* worker_main(void* arg) {
    (void)arg;
    in_worker = true;
    KHeap* heap = dc_heap_create("parallel");
    KHeap* before = dc_heap_enter(heap);
    WorkerVm w = { 0 };
    for (;;) {
        pthread_mutex_lock(&pool.lock);
        while (!pool.head && !pool.stopping) pthread_cond_wait(&pool.cond, &pool.lock);
        if (pool.stopping) {
            pthread_mutex_unlock(&pool.lock);
            break;
        }
        Ticket* t = pool.head;
        pool.head = t->next;
        if (!pool.head) pool.tail = NULL;
        pthread_mutex_unlock(&pool.lock);
        batch_work(t->batch, &w);
        batch_release(t->batch);
        free(t);
    }
    worker_vm_drop(&w);
    dc_heap_enter(before);
    dc_heap_destroy(heap);
    return NULL;
}

static size_t core_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    return n > 64 ? 64 : (size_t)n;
}

// Arranca los hilos la primera vez. false si no pudo ninguno.
static bool pool_start(void) {
    pthread_mutex_lock(&pool.lock);
    if (!pool.started) {
        pool.started = true;
        size_t want = core_count();
        pool.threads = calloc(want, sizeof *pool.threads);
        for (size_t i = 0; pool.threads && i < want; i++) {
            if (pthread_create(&pool.threads[pool.count], NULL, worker_main, NULL) != 0) break;
            pool.count++;
        }
    }
    bool ok = pool.count > 0;
    pthread_mutex_unlock(&pool.lock);
    return ok;
}

// Reparte el trabajo en `n` hilos (cada uno con su referencia).
static bool pool_submit(Batch* b, size_t n) {
    Ticket* list = NULL;
    for (size_t i = 0; i < n; i++) {
        Ticket* t = malloc(sizeof *t);
        if (!t) break;
        atomic_fetch_add(&b->refs, 1);
        *t = (Ticket){ .batch = b, .next = list };
        list = t;
    }
    if (!list) return false;
    pthread_mutex_lock(&pool.lock);
    for (Ticket* t = list; t;) {
        Ticket* next = t->next;
        t->next = NULL;
        if (pool.tail) pool.tail->next = t;
        else pool.head = t;
        pool.tail = t;
        t = next;
    }
    pthread_cond_broadcast(&pool.cond);
    pthread_mutex_unlock(&pool.lock);
    return true;
}

__attribute__((destructor)) static void pool_stop(void) {
    pthread_mutex_lock(&pool.lock);
    pool.stopping = true;
    pthread_cond_broadcast(&pool.cond);
    size_t count = pool.count;
    pthread_mutex_unlock(&pool.lock);
    running_stop(NULL);
    for (size_t i = 0; i < count; i++) pthread_join(pool.threads[i], NULL);
    free(pool.threads);
    while (pool.head) {
        Ticket* t = pool.head;
        pool.head = t->next;
        batch_release(t->batch);
        free(t);
    }
    pthread_mutex_lock(&image_lock);
    image_release(image_cache.image);
    image_cache.image = NULL;
    pthread_mutex_unlock(&image_lock);
}

// ---------------------------------------------------------------------------
// La espera
// ---------------------------------------------------------------------------

BEGIN_WAITER_CONTEXT(Parallel)
    Batch* batch;
END_WAITER_CONTEXT(Parallel)

WAITER_CHECK(Parallel) { return atomic_load(&ctx->batch->done); }

WAITER_COMPLETE(Parallel) {
    Batch* b = ctx->batch;
    if (!b->map) {
        dc_retain(b->results[0]);
        return b->results[0];
    }
    KValue out = dc_array_new(b->count ? b->count : 1);
    for (uint32_t i = 0; i < b->count; i++) dc_array_push(out, b->results[i]);
    return out;
}

WAITER_CLEANUP(Parallel) {
    // Cancelada (o ya leída): lo que falte no se ejecuta y lo que esté en marcha se corta.
    atomic_store(&ctx->batch->cancelled, true);
    running_stop(ctx->batch);
    batch_release(ctx->batch);
}

// ---------------------------------------------------------------------------
// Lo que se pasa a los hilos
// ---------------------------------------------------------------------------

// ¿Son solo datos (lo que se puede copiar a otro hilo)?
static bool plain_data(KValue v, int depth);

typedef struct {
    int depth;
    bool ok;
} PlainCheck;

static bool plain_entry(const char* key, KValue value, void* ud) {
    (void)key;
    PlainCheck* c = ud;
    c->ok = plain_data(value, c->depth + 1);
    return c->ok;
}

static bool plain_data(KValue v, int depth) {
    if (depth > 32) return false;
    if (!kv_is_handle(v) || dc_is_string(v)) return true;
    if (dc_is_array(v)) {
        uint32_t n = dc_array_len(v);
        for (uint32_t i = 0; i < n; i++) {
            if (!plain_data(dc_array_get(v, i), depth + 1)) return false;
        }
        return true;
    }
    if (dc_is_dict(v)) {
        if (dc_dict_has(v, "__call")) return false;   // un closure
        PlainCheck c = { depth, true };
        dc_dict_foreach(v, plain_entry, &c);
        return c.ok;
    }
    return false;
}

static bool snapshot_entry(const char* key, KValue value, void* ud) {
    if (kv_type(value) != TYPE_USER_FUNCTION && plain_data(value, 0)) dc_dict_put(*(KValue*)ud, key, value);
    return true;
}

// Las variables globales que son datos, compartidas.
static KValue globals_snapshot(struct VM* vm) {
    KValue local = dc_tree_new();
    if (dc_is_dict(vm->globals)) dc_dict_foreach(vm->globals, snapshot_entry, &local);
    KValue shared = dc_share(local);
    dc_release(local);
    return shared;
}

// La posición de la función en la tabla del programa (o -1).
static int64_t function_index(struct VM* vm, KValue fn) {
    for (uint32_t i = 0; i < vm->function_count; i++) {
        if (kv__identical(vm->functions[i], fn)) return i;
    }
    return -1;
}

// Prepara y lanza el trabajo; devuelve la espera (o null con el error dicho).
static KValue start(KContext* ctx, const char* name, KValue fn, KValue items, KValue args) {
    struct VM* vm = kctx_vm(ctx);
    if (!vm || !kfn_outside_daemon(ctx, name)) return KV_NULL;
    KValue env = KV_NULL;
    if (kv_type(fn) != TYPE_USER_FUNCTION && dc_is_dict(fn)) {
        env = dc_dict_get(fn, "__env");
        fn = dc_dict_get(fn, "__call");
    }
    int64_t index = kv_type(fn) == TYPE_USER_FUNCTION ? function_index(vm, fn) : -1;
    if (index < 0) {
        LOG_ERROR("%s: expects a function of the script", name);
        return KV_NULL;
    }
    if (!kv_is_null(env) && !plain_data(env, 0)) {
        LOG_ERROR("%s: the function captures something that is not data (a function or a module)", name);
        return KV_NULL;
    }
    if (!plain_data(items, 0) || !plain_data(args, 0)) {
        LOG_ERROR("%s: only data (numbers, text, arrays and objects) can go to another core", name);
        return KV_NULL;
    }

    Batch* b = calloc(1, sizeof *b);
    if (!b) return KV_NULL;
    atomic_init(&b->refs, 1);   // la de la espera
    b->image = image_of(vm);
    b->fn_index = (uint32_t)index;
    b->map = !kv_is_null(items);
    b->count = b->map ? dc_array_len(items) : 1;
    b->results = calloc(b->count ? b->count : 1, sizeof *b->results);
    atomic_init(&b->remaining, b->count);
    if (!b->image || !b->results) {
        batch_release(b);
        return KV_NULL;
    }
    b->env = dc_share(env);   // null sigue null
    b->globals = globals_snapshot(vm);
    b->items = dc_share(items);
    b->args = dc_share(args);   // run sin argumentos: null
    if (b->count == 0) atomic_store(&b->done, true);

    // Dentro de un trabajo, o sin hilos: aquí mismo.
    if (b->count > 0) {
        size_t threads = in_worker || !pool_start() ? 0 : pool.count;
        if (threads == 0 || !pool_submit(b, b->count < threads ? b->count : threads)) {
            WorkerVm w = { 0 };
            batch_work(b, &w);
            worker_vm_drop(&w);
        }
    }

    ParallelContext* pc = WAITER_NEW_CONTEXT(Parallel);
    if (!pc) {
        atomic_store(&b->cancelled, true);
        batch_release(b);
        return KV_NULL;
    }
    pc->batch = b;
    return waiter_start_wake(vm, WAITER_SPEC(Parallel, pc, "parallel"));
}

// ---------------------------------------------------------------------------
// Funciones
// ---------------------------------------------------------------------------

KFN_ARGS(parallel_map) {
    Args* a = argsNew(2);
    argAdd(a, "list", ARG_ARR, KV_NULL);
    argAdd(a, "fn", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(parallel_map) {
    return "Calls fn(item, index) for each item on other cores: a waiter with the results in order";
}
KFN_FUN(parallel_map) {
    (void)self;
    KValue list = kfn_arg(args, 0);
    KValue fn = kfn_arg(args, 1);
    if (!dc_is_array(list)) {
        LOG_ERROR("parallel.map: expects a list and a function");
        return KV_NULL;
    }
    return start(ctx, "parallel.map", fn, list, KV_NULL);
}

KFN_ARGS(parallel_run) {
    Args* a = argsNew(2);
    argAdd(a, "fn", ARG_ANY, KV_NULL);
    argAdd(a, "args", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(parallel_run) { return "Calls fn(args...) on another core: a waiter with its result"; }
KFN_FUN(parallel_run) {
    (void)self;
    KValue fn = kfn_arg(args, 0);
    KValue list = kfn_arg(args, 1);
    if (!kv_is_null(list) && !dc_is_array(list)) {
        LOG_ERROR("parallel.run: the arguments go in a list: parallel.run(fn, [a, b])");
        return KV_NULL;
    }
    return start(ctx, "parallel.run", fn, KV_NULL, list);
}

KFN_DESC(parallel_cores) { return "How many threads run the work (the cores of the machine, up to 64)"; }
KFN_FUN(parallel_cores) {
    (void)ctx;
    (void)self;
    (void)args;
    return kv_int((int64_t)core_count());
}
