// Quitar una VM del scheduler mientras los workers la ejecutan (parar o recargar un
// script): ninguno puede tomarla después. Incluye scheduler.c para preparar la tabla.
#include "../src/scheduler.c"
#include <assert.h>
#include "VMInstruction.h"
#include "bytecode.h"

static VM* make_vm(size_t pairs) {
    VM* vm = createVm("vm", "vm", true);   // dir=true: no carga archivo
    assert(vm);
    BcStruct* bc = calloc(1, sizeof(BcStruct));
    bc->header = KV_NULL;
    bc->buffer_obj = dc_buffer_new(pairs * 2);
    bc->buffer = dc_buffer_ptr(bc->buffer_obj);
    for (size_t k = 0; k < pairs; k++) {
        uint8_t ops[2] = { OP_PUSH_NULL, OP_POP };
        dcb_write(bc->buffer, ops, 2);
    }
    vm->bytecode = bc;
    vm->running = true;
    return vm;
}

// Lo que ve un worker si otro acaba su cuanto justo cuando detach la está quitando:
// suelta, en READY y con detaching. detach la libera en seguida: no se puede tomar.
static void test_not_taken(void) {
    VM* vm = make_vm(1000);
    VMTask* task = calloc(1, sizeof *task);
    task->vm = vm;
    atomic_init(&task->assigned_worker, -1);
    atomic_store(&task->state, VM_TASK_READY);
    atomic_store(&task->detaching, true);
    pthread_mutex_lock(&scheduler_state.lock);
    scheduler_state.tasks[scheduler_state.task_count++] = task;
    pthread_cond_broadcast(&scheduler_state.cond);
    pthread_mutex_unlock(&scheduler_state.lock);
    ensure_workers();
    struct timespec ts = {0, 300000000L};
    nanosleep(&ts, NULL);
    pthread_mutex_lock(&scheduler_state.lock);
    assert(atomic_load(&task->instructions_executed) == 0 && "a worker took a task that is being removed");
    scheduler_state.task_count = 0;
    scheduler_state.tasks[0] = NULL;
    pthread_mutex_unlock(&scheduler_state.lock);
    free(task);
}

static void* detach_it(void* vm) {
    vm_scheduler_detach(vm);
    return NULL;
}

// De verdad, muchas veces y desde dos hilos (ASan y TSan ven si se usa lo liberado).
static void test_detach_running(void) {
    VM* vm = make_vm(200000);
    for (int i = 0; i < 300; i++) {
        vm->pc = 0;
        vm->running = true;
        vm_scheduler_attach(vm, "vm");
        struct timespec ts = {0, (i % 10) * 20000L};
        nanosleep(&ts, NULL);
        pthread_t a, b;
        pthread_create(&a, NULL, detach_it, vm);
        pthread_create(&b, NULL, detach_it, vm);
        pthread_join(a, NULL);
        pthread_join(b, NULL);
        VmTaskInfo info;
        assert(!vm_scheduler_info(vm, &info));
    }
}

int main(void) {
    vm_scheduler_init(4, 64);
    vm_scheduler_set_quiet(true);
    test_not_taken();
    test_detach_running();
    vm_scheduler_shutdown();
    puts("test_scheduler_detach: OK");
    return 0;
}
