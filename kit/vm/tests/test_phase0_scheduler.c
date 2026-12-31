// Fase 0: varias VMs en el scheduler multinúcleo, a la vez que un hilo
// externo limpia esperas (como hace el hilo de waiters). Pensado para TSan.
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "VMInstruction.h"
#include "bytecode.h"
#include "scheduler.h"

#define NVMS   8
#define NINSTR 20000

static VM* make_vm(int i) {
    char name[32];
    snprintf(name, sizeof name, "vm%d", i);
    VM* vm = createVm(name, name, true);   // dir=true: no carga archivo
    assert(vm);
    BcStruct* bc = calloc(1, sizeof(BcStruct));
    bc->header = KV_NULL;
    bc->buffer_obj = dc_buffer_new(NINSTR);
    bc->buffer = dc_buffer_ptr(bc->buffer_obj);
    for (int k = 0; k < NINSTR / 2; k++) {
        uint8_t ops[2] = { OP_PUSH_NULL, OP_POP };
        dcb_write(bc->buffer, ops, 2);
    }
    vm->bytecode = bc;
    vm->running = true;
    return vm;
}

static VM* vms[NVMS];
static _Atomic int stop_flag = 0;

static void* fake_waiter_thread(void* arg) {
    (void)arg;
    while (!atomic_load(&stop_flag)) {
        for (int i = 0; i < NVMS; i++) vm_clear_wait_state(vms[i]);
    }
    return NULL;
}

// Espera a que terminen y las quita del scheduler, como el demonio
// (kscripts_revisar y detener_vm, en src/demonio/scripts.c).
static void wait_all(void) {
    for (int i = 0; i < NVMS; i++) {
        VmTaskInfo info;
        for (;;) {
            assert(vm_scheduler_info(vms[i], &info));
            if (info.state == VM_TASK_HALTED) break;
            usleep(1000);
        }
        assert(vm_scheduler_detach(vms[i]));
    }
}

int main(void) {
    for (int i = 0; i < NVMS; i++) vms[i] = make_vm(i);
    vm_scheduler_init(NVMS, 64);
    pthread_t t;
    pthread_create(&t, NULL, fake_waiter_thread, NULL);
    for (int i = 0; i < NVMS; i++) vm_scheduler_attach(vms[i], "vm");
    wait_all();
    atomic_store(&stop_flag, 1);
    pthread_join(t, NULL);
    vm_scheduler_shutdown();
    for (int i = 0; i < NVMS; i++) {
        // Todas ejecutaron hasta el final del bytecode
        assert(vms[i]->pc == vms[i]->bytecode->buffer->head);
        assert(!vms[i]->running);
    }
    puts("test_phase0_scheduler: OK");
    return 0;
}
