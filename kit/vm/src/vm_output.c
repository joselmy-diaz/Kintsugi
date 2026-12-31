#define _GNU_SOURCE
#include "vm_output.h"
#include <stdlib.h>
#include <stdatomic.h>

static _Atomic(VmOutputHook) g_hook = NULL;
static void* _Atomic g_hook_user = NULL;
static _Thread_local struct VM* t_current = NULL;

void vm_output_set_hook(VmOutputHook hook, void* user) {
    atomic_store(&g_hook_user, user);
    atomic_store(&g_hook, hook);
}

static int vm_output_hooked(void) { return atomic_load(&g_hook) != NULL; }

void vm_write(struct VM* vm, const char* text, size_t len) {
    if (!text || len == 0) return;
    VmOutputHook hook = atomic_load(&g_hook);
    if (!hook) {
        fwrite(text, 1, len, stdout);
        return;
    }
    hook(vm ? vm : t_current, text, len, atomic_load(&g_hook_user));
}

struct VM* vm_current(void) { return t_current; }
void vm_set_current(struct VM* vm) { t_current = vm; }

void vm_out_begin(VmOut* out) {
    out->buf = NULL;
    out->len = 0;
    out->file = NULL;
    if (vm_output_hooked()) out->file = open_memstream(&out->buf, &out->len);
    if (!out->file) out->file = stdout;
}

void vm_out_end(VmOut* out, struct VM* vm) {
    if (out->file && out->file != stdout) {
        fclose(out->file);
        vm_write(vm, out->buf, out->len);
        free(out->buf);
    }
    out->file = NULL;
    out->buf = NULL;
    out->len = 0;
}
