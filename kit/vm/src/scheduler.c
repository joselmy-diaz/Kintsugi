#include "scheduler.h"
#include "waiter.h"
#include "logging.h"
#include "vm_output.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <unistd.h>
#include <stdatomic.h>

#ifndef ARRAY_GROW_STEP
#define ARRAY_GROW_STEP 4
#endif

// Detectar número de cores CPU disponibles
static size_t get_cpu_count(void) {
    long nprocs = sysconf(_SC_NPROCESSORS_ONLN);
    return (nprocs > 0) ? (size_t)nprocs : 1;
}

typedef struct {
    VM* vm;
    _Atomic VMTaskState state;
    char label[64];
    _Atomic uint64_t instructions_executed;
    _Atomic double execution_time_ms;
    double start_time;
    _Atomic int assigned_worker;  // Worker thread que ejecuta esta tarea (-1 = sin asignar)
    _Atomic bool detaching;       // vm_scheduler_detach la está quitando
} VMTask;

// Thread pool worker
typedef struct {
    pthread_t thread;
    int worker_id;
    _Atomic bool active;
    _Atomic uint64_t tasks_processed;
} WorkerThread;

static struct {
    VMTask** tasks;  // Array de punteros a VMTask
    size_t task_count;
    size_t task_capacity;
    size_t quantum;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    _Atomic bool running;
    
    // Multi-core thread pool
    WorkerThread* workers;
    size_t worker_count;
    _Atomic size_t next_task_index;  // Para round-robin work distribution
    _Atomic bool quiet;
} scheduler_state = {
    .tasks = NULL,
    .task_count = 0,
    .task_capacity = 0,
    .quantum = 0,
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .cond = PTHREAD_COND_INITIALIZER,
    .running = false,
    .workers = NULL,
    .worker_count = 0,
    .next_task_index = 0
};

static double monotonic_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

static ssize_t find_task(VM* vm) {
    if (!scheduler_state.tasks) return -1;
    for (size_t i = 0; i < scheduler_state.task_count; ++i) {
        VMTask* task = scheduler_state.tasks[i];
        if (task && task->vm == vm) {
            return (ssize_t)i;
        }
    }
    return -1;
}

// Worker thread function - ejecuta tareas en paralelo
static void* worker_thread_func(void* arg) {
    WorkerThread* worker = (WorkerThread*)arg;
    atomic_store(&worker->active, true);
    
    while (atomic_load(&scheduler_state.running)) {
        bool processed = false;
        
        pthread_mutex_lock(&scheduler_state.lock);
        size_t task_count = scheduler_state.task_count;
        
        // Buscar tarea disponible con lock global
        VMTask* task = NULL;
        for (size_t i = 0; i < task_count && !task; i++) {
            VMTask* candidate = scheduler_state.tasks[i];
            // La que se está quitando no se toma: su worker pudo dejarla en
            // READY al acabar el cuanto, y detach la libera en cuanto se suelta.
            if (!candidate || atomic_load(&candidate->detaching)) continue;
            
            int expected = -1;
            VMTaskState st = atomic_load(&candidate->state);
            // Una VM en espera vuelve a estar lista cuando su waiter termina
            if (st == VM_TASK_WAITING && !vm_is_waiting(candidate->vm)) {
                st = VM_TASK_READY;
            }
            if (st == VM_TASK_READY &&
                atomic_compare_exchange_strong_explicit(&candidate->assigned_worker, &expected,
                    worker->worker_id, memory_order_acq_rel, memory_order_relaxed)) {
                task = candidate;
            }
        }
        pthread_mutex_unlock(&scheduler_state.lock);
        
        if (task) {
            // Ejecutar un cuanto de instrucciones. La VM es nuestra hasta que
            // soltemos assigned_worker: ningún otro worker la toca.
            double step_start = monotonic_seconds();
            vm_set_current(task->vm);
            VmStepResult result = vm_step(task->vm, scheduler_state.quantum);
            vm_set_current(NULL);
            double step_time = monotonic_seconds() - step_start;
            
            // Actualizar estadísticas
            atomic_fetch_add(&task->instructions_executed, scheduler_state.quantum);
            double old_time = atomic_load(&task->execution_time_ms);
            atomic_store(&task->execution_time_ms, old_time + step_time * 1000.0);
            
            // Traducir el resultado del paso a un estado de tarea
            VMTaskState next_state;
            switch (result) {
                case VM_STEP_RUNNING: next_state = VM_TASK_READY;   break;
                case VM_STEP_WAITING: next_state = VM_TASK_WAITING; break;
                default:              next_state = VM_TASK_HALTED;  break;
            }
            // Una tarea que se está quitando (detach) se queda en HALTED.
            if (!atomic_load(&task->detaching)) atomic_store(&task->state, next_state);
            
            // Soltar la VM con release: el siguiente worker que la tome con
            // el CAS (acq_rel) ve todo lo que este worker escribió en ella.
            atomic_store_explicit(&task->assigned_worker, -1, memory_order_release);
            
            atomic_fetch_add(&worker->tasks_processed, 1);
            processed = true;
        }
        
        if (!processed) {
            // Esperar con condition variable en lugar de busy-wait
            pthread_mutex_lock(&scheduler_state.lock);
            
            // Timeout de 100ms para re-verificar periódicamente
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 100000000L; // 100ms
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            
            pthread_cond_timedwait(&scheduler_state.cond, &scheduler_state.lock, &ts);
            pthread_mutex_unlock(&scheduler_state.lock);
        }
    }
    
    atomic_store(&worker->active, false);
    LOG_INFO("Worker %d finalizado", worker->worker_id);
    return NULL;
}

// Gancho del servicio de esperas: terminó un waiter de `vm` (o que `vm`
// esperaba con await). Despierta a los workers para que la retomen ya, sin
// esperar a su revisión periódica.
static void scheduler_waiter_done(VM* vm) {
    (void)vm;
    pthread_mutex_lock(&scheduler_state.lock);
    pthread_cond_broadcast(&scheduler_state.cond);
    pthread_mutex_unlock(&scheduler_state.lock);
}

// Arranque de los workers (con la primera VM, ver ensure_workers). Su propio
// cerrojo: se crean y se anuncian (LOG_INFO) sin el del scheduler, porque en
// el demonio el registro toma el cerrojo de los scripts, y el demonio toma
// ese antes que el del scheduler (vm_scheduler_info desde status): con los
// dos a la vez en distinto orden habría un bloqueo mutuo.
static pthread_mutex_t workers_start_lock = PTHREAD_MUTEX_INITIALIZER;

// Crea `count` workers y los publica en scheduler_state (bajo su cerrojo).
static void init_worker_threads(size_t count) {
    WorkerThread* workers = calloc(count, sizeof(WorkerThread));
    if (!workers) {
        LOG_ERROR("Could not create the thread pool");
        return;
    }
    LOG_INFO("Starting thread pool with %zu workers (available cores: %zu)", 
           count, get_cpu_count());
    
    size_t started = 0;
    for (size_t i = 0; i < count; i++) {
        workers[i].worker_id = i;
        atomic_store(&workers[i].active, false);
        atomic_store(&workers[i].tasks_processed, 0);
        
        if (pthread_create(&workers[i].thread, NULL, worker_thread_func, &workers[i]) != 0) {
            LOG_ERROR("Could not create worker thread %zu", i);
            break;
        }
        started++;
    }
    pthread_mutex_lock(&scheduler_state.lock);
    scheduler_state.workers = workers;
    scheduler_state.worker_count = started;
    pthread_mutex_unlock(&scheduler_state.lock);
}

// Los workers, si aún no están y el scheduler sigue en marcha.
static void ensure_workers(void) {
    pthread_mutex_lock(&workers_start_lock);
    pthread_mutex_lock(&scheduler_state.lock);
    bool needed = !scheduler_state.workers && atomic_load(&scheduler_state.running);
    pthread_mutex_unlock(&scheduler_state.lock);
    if (needed) init_worker_threads(get_cpu_count());
    pthread_mutex_unlock(&workers_start_lock);
}

// Detener thread pool (si llegó a arrancar: ver vm_scheduler_attach). Los
// hilos se toman bajo el cerrojo, por si un attach los estuviera creando.
static void shutdown_worker_threads(void) {
    pthread_mutex_lock(&workers_start_lock);   // por si ensure_workers los está creando
    pthread_mutex_lock(&scheduler_state.lock);
    WorkerThread* workers = scheduler_state.workers;
    size_t count = scheduler_state.worker_count;
    scheduler_state.workers = NULL;
    scheduler_state.worker_count = 0;
    pthread_mutex_unlock(&scheduler_state.lock);
    pthread_mutex_unlock(&workers_start_lock);
    if (!workers) return;
    
    LOG_INFO("Deteniendo thread pool...");
    
    // Esperar a que todos los workers terminen
    for (size_t i = 0; i < count; i++) {
        pthread_join(workers[i].thread, NULL);
        uint64_t processed = atomic_load(&workers[i].tasks_processed);
        LOG_INFO("Worker %d processed %lu tasks",  workers[i].worker_id, processed);
    }
    
    free(workers);
}

void vm_scheduler_init(size_t max_tasks, size_t quantum) {
    // Crear array simple para tareas
    scheduler_state.task_capacity = max_tasks ? max_tasks : 10;
    scheduler_state.tasks = (VMTask**)calloc(scheduler_state.task_capacity, sizeof(VMTask*));
    scheduler_state.task_count = 0;
    
    if (!scheduler_state.tasks) {
        LOG_ERROR("Could not initialize the scheduler");
        return;
    }
    
    scheduler_state.quantum = quantum ? quantum : 64;
    atomic_store(&scheduler_state.running, true);
    atomic_store(&scheduler_state.next_task_index, 0);
    
    // Los hilos (uno por núcleo) no se crean aquí, sino con la primera VM que
    // se le da (vm_scheduler_attach): un proceso que no le da ninguna, como
    // kintsugictl o la VM sola, no paga su arranque (~1,3 ms con 16 núcleos).
    waiter_set_done_hook(scheduler_waiter_done);
    
    LOG_INFO("Scheduler multi-core listo (los workers arrancan con la primera VM), quantum=%zu",
             scheduler_state.quantum);
}

void vm_scheduler_attach(VM* vm, const char* label) {
    if (!vm) return;
    
    // Crear nueva tarea
    VMTask* task = (VMTask*)calloc(1, sizeof(VMTask));
    if (!task) return;
    
    task->vm = vm;
    atomic_store(&task->state, VM_TASK_READY);
    atomic_store(&task->instructions_executed, 0);
    atomic_store(&task->execution_time_ms, 0.0);
    task->start_time = monotonic_seconds();
    atomic_init(&task->assigned_worker, -1);
    snprintf(task->label, sizeof(task->label), "%s", label ? label : "vm");
    
    // La primera VM arranca los workers (uno por núcleo), fuera del cerrojo
    // del scheduler (ver workers_start_lock). Si la ven antes de que esté en
    // la tabla, no pasa nada: el broadcast de abajo los despierta.
    ensure_workers();

    // Agregar al array con lock
    pthread_mutex_lock(&scheduler_state.lock);
    
    // Expandir si es necesario
    if (scheduler_state.task_count >= scheduler_state.task_capacity) {
        size_t new_capacity = scheduler_state.task_capacity * 2;
        VMTask** new_tasks = (VMTask**)realloc(scheduler_state.tasks, new_capacity * sizeof(VMTask*));
        if (new_tasks) {
            scheduler_state.tasks = new_tasks;
            scheduler_state.task_capacity = new_capacity;
        } else {
            pthread_mutex_unlock(&scheduler_state.lock);
            free(task);
            return;
        }
    }
    
    scheduler_state.tasks[scheduler_state.task_count++] = task;
    pthread_mutex_unlock(&scheduler_state.lock);
    
    pthread_cond_broadcast(&scheduler_state.cond);  // Despertar workers
}

void vm_scheduler_shutdown(void) {
    waiter_set_done_hook(NULL);
    atomic_store(&scheduler_state.running, false);
    pthread_cond_broadcast(&scheduler_state.cond);
    
    // Detener workers primero
    shutdown_worker_threads();
    
    LOG_INFO("Building scheduler statistics...");
    
    // Mostrar estadísticas de cada VM
    if (atomic_load(&scheduler_state.quiet)) {
        for (size_t i = 0; scheduler_state.tasks && i < scheduler_state.task_count; i++)
            free(scheduler_state.tasks[i]);
    } else if (scheduler_state.tasks && scheduler_state.task_count > 0) {
        printf("\n📊 STATISTICS PER VM (MULTI-CORE):\n");
        printf("═══════════════════════════════════════════════════════════════\n");
        for (size_t i = 0; i < scheduler_state.task_count; i++) {
            VMTask* task = scheduler_state.tasks[i];
            if (!task) continue;
                
                double lifetime = monotonic_seconds() - task->start_time;
                uint64_t cycles = atomic_load(&task->instructions_executed);
                double exec_time = atomic_load(&task->execution_time_ms);
                
                printf("  VM: %-45s\n", task->label);
                printf("    Ciclos ejecutados: %10lu\n", cycles);
                printf("    Run time:          %10.3f ms\n", exec_time);
                printf("    Tiempo total:      %10.3f ms\n", lifetime * 1000.0);
                if (exec_time > 0 && cycles > 0) {
                    double avg_cycle_time = exec_time / cycles;
                    printf("    Tiempo/ciclo:      %10.3f μs\n", avg_cycle_time * 1000.0);
                }
                printf("  ───────────────────────────────────────────────────────────\n");
                
                // Liberar memoria
                free(task);
            }
            printf("═══════════════════════════════════════════════════════════════\n");
    }
    
    // Liberar array
    if (scheduler_state.tasks) {
        free(scheduler_state.tasks);
        scheduler_state.tasks = NULL;
        scheduler_state.task_count = 0;
        scheduler_state.task_capacity = 0;
    }
}

bool vm_scheduler_detach(VM* vm) {
    if (!vm) return false;
    pthread_mutex_lock(&scheduler_state.lock);
    ssize_t index = find_task(vm);
    if (index < 0) {
        pthread_mutex_unlock(&scheduler_state.lock);
        return false;
    }
    VMTask* task = scheduler_state.tasks[index];
    // Ya la está quitando otro hilo: la libera él. Aquí solo se espera a que
    // salga de la tabla (sin mirar `task`, que puede no existir ya).
    if (atomic_load(&task->detaching)) {
        while (find_task(vm) >= 0) {
            pthread_mutex_unlock(&scheduler_state.lock);
            struct timespec ts = {0, 200000L};
            nanosleep(&ts, NULL);
            pthread_mutex_lock(&scheduler_state.lock);
        }
        pthread_mutex_unlock(&scheduler_state.lock);
        return true;
    }
    // Con el candado puesto ningún worker puede tomarla (el CAS se hace con
    // el candado): HALTED evita que la vuelvan a elegir.
    atomic_store(&task->detaching, true);
    atomic_store(&task->state, VM_TASK_HALTED);
    pthread_mutex_unlock(&scheduler_state.lock);

    // Esperar a que el worker que la ejecuta (si hay) termine su cuanto. Una
    // llamada anidada (un map con un bucle dentro) no acaba con él: se le
    // pide que pare y, si está en una espera, se cancela cada 100 ms.
    atomic_store(&vm->stop_requested, true);
    for (int i = 1; atomic_load_explicit(&task->assigned_worker, memory_order_acquire) != -1; i++) {
        struct timespec ts = {0, 200000L};
        nanosleep(&ts, NULL);
        if (i % 500 == 0) waiter_cancel_owner(vm, 0);
    }
    atomic_store(&vm->stop_requested, false);   // un módulo sigue con ella en su hilo

    pthread_mutex_lock(&scheduler_state.lock);
    index = find_task(vm);
    if (index >= 0) {
        for (size_t i = (size_t)index; i + 1 < scheduler_state.task_count; i++)
            scheduler_state.tasks[i] = scheduler_state.tasks[i + 1];
        scheduler_state.task_count--;
        scheduler_state.tasks[scheduler_state.task_count] = NULL;
    }
    pthread_mutex_unlock(&scheduler_state.lock);
    free(task);
    return true;
}

// Quien toma una VM desde fuera (vm_scheduler_with) no es un worker.
#define SCHEDULER_FUERA (-2)

int vm_scheduler_with(VM* vm, int timeout_ms, void (*fn)(VM* vm, void* ud), void* ud) {
    if (!vm || !fn) return 0;
    double limite = monotonic_seconds() + (timeout_ms > 0 ? timeout_ms : 0) / 1000.0;
    VMTask* task = NULL;
    for (;;) {
        // El CAS con el candado puesto, como los workers: así detach no
        // libera la tarea entre buscarla y tomarla (espera a que se suelte).
        pthread_mutex_lock(&scheduler_state.lock);
        ssize_t index = find_task(vm);
        if (index < 0) {
            pthread_mutex_unlock(&scheduler_state.lock);
            return 0;
        }
        VMTask* candidate = scheduler_state.tasks[index];
        int expected = -1;
        if (!atomic_load(&candidate->detaching) &&
            atomic_compare_exchange_strong_explicit(&candidate->assigned_worker, &expected, SCHEDULER_FUERA,
                                                    memory_order_acq_rel, memory_order_relaxed))
            task = candidate;
        pthread_mutex_unlock(&scheduler_state.lock);
        if (task) break;
        if (monotonic_seconds() >= limite) return -1;
        struct timespec ts = {0, 200000L};
        nanosleep(&ts, NULL);
    }
    struct VM* antes = vm_current();
    vm_set_current(vm);
    fn(vm, ud);
    vm_set_current(antes);
    // Como un worker al acabar su cuanto: release para el siguiente.
    atomic_store_explicit(&task->assigned_worker, -1, memory_order_release);
    pthread_cond_broadcast(&scheduler_state.cond);
    return 1;
}

bool vm_scheduler_info(VM* vm, VmTaskInfo* info) {
    if (!vm || !info) return false;
    pthread_mutex_lock(&scheduler_state.lock);
    ssize_t index = find_task(vm);
    if (index >= 0) {
        VMTask* task = scheduler_state.tasks[index];
        VMTaskState st = atomic_load(&task->state);
        if (st == VM_TASK_WAITING && !vm_is_waiting(vm) &&
            atomic_load(&task->assigned_worker) == -1) st = VM_TASK_READY;
        info->state = st;
        info->instructions = atomic_load(&task->instructions_executed);
        info->cpu_ms = atomic_load(&task->execution_time_ms);
        info->lifetime_s = monotonic_seconds() - task->start_time;
    }
    pthread_mutex_unlock(&scheduler_state.lock);
    return index >= 0;
}

void vm_scheduler_counts(size_t* tasks, size_t* workers) {
    pthread_mutex_lock(&scheduler_state.lock);
    if (tasks) *tasks = scheduler_state.task_count;
    if (workers) *workers = scheduler_state.worker_count;
    pthread_mutex_unlock(&scheduler_state.lock);
}

void vm_scheduler_set_quiet(bool quiet) {
    atomic_store(&scheduler_state.quiet, quiet);
}
