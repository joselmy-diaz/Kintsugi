// Información, módulos y estado de la VM para los plugins (kintsugi_vm_api.h).
#include "kintsugi_vm_api.h"
#include "VMInstruction.h"
#include "config.h"
#include "demonio/demonio.h"
#include "kintsugi_plugin_api.h"
#include "plugin_autoload.h"
#include "scheduler.h"
#include "waiter.h"
#include "jit/jit.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// ============================================================================
// Información
// ============================================================================

#if defined(__x86_64__)
#define KVM_ARCH "x86_64"
#elif defined(__aarch64__)
#define KVM_ARCH "aarch64"
#elif defined(__i386__)
#define KVM_ARCH "x86"
#elif defined(__arm__)
#define KVM_ARCH "arm"
#elif defined(__riscv)
#define KVM_ARCH "riscv"
#else
#define KVM_ARCH "unknown"
#endif

#if defined(__linux__)
#define KVM_OS "linux"
#elif defined(__APPLE__)
#define KVM_OS "macos"
#else
#define KVM_OS "unix"
#endif

void kvm_info(struct VM* vm, KvmInfo* out) {
    if (!out) return;
    *out = (KvmInfo){
        .version = KVM_VERSION,
        .api_version = KVM_API_VERSION,
#if defined(KINTSUGI_VALUE_MODEL_ID32)
        .value_model = "ID32",
#else
        .value_model = "KV64",
#endif
        .platform = KVM_OS "-" KVM_ARCH,
        .plugins_dir = PLUGINS_DIR,
        .in_daemon = kvm_in_daemon(vm),
    };
}

uint64_t kvm_state_version(const VM* vm) { return vm_state_version(vm); }

size_t kvm_position(const VM* vm) { return vm ? vm->pc : 0; }

const char* kvm_script_path(struct VM* vm) {
    return vm && vm->file && strchr(vm->file, '/') ? vm->file : NULL;
}

bool kvm_in_daemon(struct VM* vm) { return vm && kdemonio_es_script(vm); }

bool kvm_path(struct VM* vm, const char* path, char* out, size_t size) {
    const char* script = path[0] == '/' ? NULL : kvm_script_path(vm);
    int folder = script ? (int)(strrchr(script, '/') + 1 - script) : 0;
    int n = snprintf(out, size, "%.*s%s", folder, script ? script : "", path);
    return n >= 0 && (size_t)n < size;
}

// ============================================================================
// Módulos y funciones
// ============================================================================

const char* kvm_arg_type_name(int type) {
    switch (type) {
        case ARG_NUM:  return "number";
        case ARG_STR:  return "string";
        case ARG_BOOL: return "bool";
        case ARG_ARR:  return "array";
        case ARG_REST: return "rest";
        default:       return "any";
    }
}

static void put_text(KValue dict, const char* key, const char* text) {
    kfn_put(dict, key, dc_string_new(text ? text : ""));
}

static void push_owned(KValue array, KValue value) {
    dc_array_push(array, value);
    dc_release(value);
}

// ---------------------------------------------------------------- módulos

typedef struct {
    KValue by_name;   // árbol nombre -> {name, plugin, functions}
} ModulesCtx;

static bool collect_modules(const PluginView* plugin, void* user_data) {
    ModulesCtx* ctx = user_data;
    for (size_t i = 0; i < plugin->function_count; i++) {
        const char* name = plugin->functions[i].module;
        KValue module = dc_dict_get(ctx->by_name, name);
        if (kv_is_null(module)) {
            module = dc_tree_new();
            put_text(module, "name", name);
            put_text(module, "plugin", plugin->name);
            dc_dict_put(module, "functions", kv_int(0));
            kfn_put(ctx->by_name, name, module);
        }
        KValue count = dc_dict_get(module, "functions");
        dc_dict_put(module, "functions", kv_int(kv_to_int64(count) + 1));
    }
    return true;
}

static bool push_module(const char* key, KValue value, void* user_data) {
    (void)key;
    dc_array_push(*(KValue*)user_data, value);
    return true;
}

KValue kvm_modules(void) {
    ModulesCtx ctx = { .by_name = dc_tree_new() };
    plugin_foreach(collect_modules, &ctx);
    KValue list = dc_array_new(8);
    dc_dict_foreach(ctx.by_name, push_module, &list);   // el árbol va ordenado
    dc_release(ctx.by_name);
    return list;
}

// ---------------------------------------------------------------- funciones

static KValue describe_args(const PluginFunction* f) {
    KValue list = dc_array_new(4);
    Args* spec = f->get_args ? f->get_args() : NULL;
    for (int i = 0; spec && i < spec->count; i++) {
        const ArgSpec* a = &spec->spec[i];
        KValue arg = dc_tree_new();
        put_text(arg, "name", a->name);
        put_text(arg, "type", kvm_arg_type_name(a->type));
        dc_dict_put(arg, "required", kv_bool(a->required));
        push_owned(list, arg);
    }
    if (spec) argsFree(spec);
    return list;
}

typedef struct {
    const char* module;
    KValue      list;    // KV_NULL hasta encontrar el módulo
} FunctionsCtx;

static bool collect_functions(const PluginView* plugin, void* user_data) {
    FunctionsCtx* ctx = user_data;
    for (size_t i = 0; i < plugin->function_count; i++) {
        const PluginFunction* f = &plugin->functions[i];
        if (strcmp(f->module, ctx->module) != 0) continue;
        if (kv_is_null(ctx->list)) ctx->list = dc_array_new(8);
        KValue fn = dc_tree_new();
        put_text(fn, "name", f->name);
        put_text(fn, "description", f->get_desc ? f->get_desc() : "");
        kfn_put(fn, "args", describe_args(f));
        push_owned(ctx->list, fn);
    }
    return true;
}

KValue kvm_functions(const char* module) {
    if (!module) return KV_NULL;
    FunctionsCtx ctx = { .module = module, .list = KV_NULL };
    plugin_foreach(collect_functions, &ctx);
    return ctx.list;
}

typedef struct {
    const char* module;
    const char* name;
    bool        found;
} HasCtx;

static bool find_function(const PluginView* plugin, void* user_data) {
    HasCtx* ctx = user_data;
    for (size_t i = 0; i < plugin->function_count && !ctx->found; i++) {
        const PluginFunction* f = &plugin->functions[i];
        ctx->found = strcmp(f->name, ctx->name) == 0 && strcmp(f->module, ctx->module) == 0;
    }
    return !ctx->found;
}

bool kvm_has(const char* path) {
    if (!path || !*path) return false;
    char module[128];
    const char* dot = strchr(path, '.');
    HasCtx ctx = { .module = "main", .name = path, .found = false };
    if (dot) {
        size_t n = (size_t)(dot - path);
        if (n == 0 || n >= sizeof module) return false;
        memcpy(module, path, n);
        module[n] = '\0';
        ctx.module = module;
        ctx.name = dot + 1;
    }
    plugin_foreach(find_function, &ctx);
    return ctx.found;
}

// ============================================================================
// Estado
// ============================================================================

// Memoria residente del proceso, de /proc/self/statm (0 si no se puede leer).
static size_t resident_kb(void) {
    FILE* f = fopen("/proc/self/statm", "re");
    if (!f) return 0;
    unsigned long size = 0, resident = 0;
    int n = fscanf(f, "%lu %lu", &size, &resident);
    fclose(f);
    long page = sysconf(_SC_PAGESIZE);
    return n == 2 && page > 0 ? (size_t)resident * (size_t)page / 1024 : 0;
}

void kvm_state(struct VM* vm, KvmState* out) {
    if (!out) return;
    *out = (KvmState){ .call_depth_max = VM_CALL_STACK_MAX };
    if (vm) {
        out->stack_depth = vm->sp;
        out->stack_capacity = vm->stack_capacity;
        out->call_depth = vm->call_depth;
        out->pending_waiters = atomic_load(&vm->pending_waiters);
        VmTaskInfo task;
        if (vm_scheduler_info(vm, &task)) {
            out->scheduled = true;
            out->instructions = task.instructions;
            out->cpu_ms = task.cpu_ms;
            out->lifetime_s = task.lifetime_s;
        }
    }
    vm_scheduler_counts(&out->vm_tasks, &out->workers);
    WaiterStats waiters = waiter_get_stats();
    out->waiters_active = waiters.active_count;
    out->waiters_completed = waiters.completed_total > 0 ? (uint64_t)waiters.completed_total : 0;
    out->memory_kb = resident_kb();
}

KValue kvm_info_value(struct VM* vm) {
    KvmInfo info;
    kvm_info(vm, &info);
    KValue d = dc_tree_new();
    put_text(d, "version", info.version);
    dc_dict_put(d, "api_version", kv_int(info.api_version));
    put_text(d, "value_model", info.value_model);
    put_text(d, "platform", info.platform);
    put_text(d, "plugins_dir", info.plugins_dir);
    dc_dict_put(d, "in_daemon", kv_bool(info.in_daemon));
    // JIT (docs/implementation/jit.md): "off", "on" o "always".
    static const char* const jit[] = { "off", "on", "always" };
    put_text(d, "jit", jit[vm_jit_mode()]);
    return d;
}

KValue kvm_state_value(struct VM* vm) {
    KvmState st;
    kvm_state(vm, &st);
    KValue d = dc_tree_new();
    dc_dict_put(d, "stack_depth", kv_int((int64_t)st.stack_depth));
    dc_dict_put(d, "stack_capacity", kv_int((int64_t)st.stack_capacity));
    dc_dict_put(d, "call_depth", kv_int((int64_t)st.call_depth));
    dc_dict_put(d, "call_depth_max", kv_int((int64_t)st.call_depth_max));
    dc_dict_put(d, "pending_waiters", kv_int(st.pending_waiters));
    dc_dict_put(d, "scheduled", kv_bool(st.scheduled));
    dc_dict_put(d, "instructions", kv_int((int64_t)st.instructions));
    dc_dict_put(d, "cpu_ms", kv_double(st.cpu_ms));
    dc_dict_put(d, "lifetime_s", kv_double(st.lifetime_s));
    dc_dict_put(d, "vm_tasks", kv_int((int64_t)st.vm_tasks));
    dc_dict_put(d, "workers", kv_int((int64_t)st.workers));
    dc_dict_put(d, "waiters_active", kv_int(st.waiters_active));
    dc_dict_put(d, "waiters_completed", kv_int((int64_t)st.waiters_completed));
    dc_dict_put(d, "memory_kb", kv_int((int64_t)st.memory_kb));
    dc_dict_put(d, "objects", kv_int((int64_t)dc_heap_live(dc_current_heap())));
    dc_dict_put(d, "jit_loops", kv_int((int64_t)vm_jit_loops(vm ? vm->bytecode : NULL)));
    return d;
}

// ============================================================================
// Memoria raíz (root)
// ============================================================================

const char* kvm_value_type(KValue v) {
    if (kv_is_null(v)) return "null";
    if (kv_is_true(v) || kv_is_false(v)) return "boolean";
    if (kv_is_number(v)) return "number";
    if (dc_is_string(v)) return "string";
    uint8_t t = kv_type(v);
    if (t == TYPE_USER_FUNCTION || t == TYPE_FUNCTION || !kv_is_null(vm_closure_function(v))) return "function";
    if (dc_is_array(v)) return "array";
    if (dc_is_dict(v)) return "object";
    if (waiter_is_waiter(v)) return "waiter";
    return "other";
}

typedef struct {
    KValue list;
} RootList;

static bool root_entry(const char* name, KValue value, void* ud) {
    RootList* l = ud;
    KValue e = dc_tree_new();
    put_text(e, "name", name);
    put_text(e, "type", kvm_value_type(value));
    dc_array_push(l->list, e);
    dc_release(e);
    return true;
}

KValue kvm_root_list(struct VM* vm) {
    if (kdemonio_es_script(vm)) return KV_NULL;
    RootList l = { dc_array_new(16) };
    pthread_rwlock_rdlock(&root_lock);
    if (dc_is_dict(root)) dc_dict_foreach(root, root_entry, &l);
    pthread_rwlock_unlock(&root_lock);
    return l.list;
}

KValue kvm_root_get(struct VM* vm, const char* name) {
    if (!name || kdemonio_es_script(vm)) return KV_NULL;
    pthread_rwlock_rdlock(&root_lock);
    KValue v = dc_is_dict(root) ? dc_dict_get(root, name) : KV_NULL;
    dc_retain(v);   // inmortal: no cambia nada, pero el contrato es "referencia nueva"
    pthread_rwlock_unlock(&root_lock);
    return v;
}

bool kvm_root_set(struct VM* vm, const char* name, KValue value) {
    if (!name || !*name || kdemonio_es_script(vm)) return false;
    vm_root_put(name, value);
    return true;
}

// ============================================================================
// exit(code) y args()
// ============================================================================

void kvm_exit(struct VM* vm, int code) {
    if (!vm) return;
    vm->exit_requested = true;
    vm->exit_code = code;
    vm->running = false;
}

bool kvm_exit_requested(const struct VM* vm, int* code) {
    if (!vm || !vm->exit_requested) return false;
    if (code) *code = vm->exit_code;
    return true;
}

// Se ponen una vez antes de ejecutar y luego solo se leen (también desde los
// workers del scheduler): el candado es por si alguien los cambia después.
static pthread_mutex_t script_args_lock = PTHREAD_MUTEX_INITIALIZER;
static char** script_args;
static int script_argc;

static void free_script_args(void) {
    for (int i = 0; i < script_argc; i++) free(script_args[i]);
    free(script_args);
    script_args = NULL;
    script_argc = 0;
}

static void free_script_args_at_exit(void) {
    pthread_mutex_lock(&script_args_lock);
    free_script_args();
    pthread_mutex_unlock(&script_args_lock);
}

static void register_free_script_args(void) { atexit(free_script_args_at_exit); }

void kvm_set_script_args(int argc, const char* const* argv) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, register_free_script_args);
    pthread_mutex_lock(&script_args_lock);
    free_script_args();
    if (argv && argc > 0) {
        script_args = calloc((size_t)argc, sizeof *script_args);
        if (script_args) {
            for (int i = 0; i < argc; i++) {
                script_args[i] = strdup(argv[i] ? argv[i] : "");
                if (!script_args[i]) break;
                script_argc = i + 1;
            }
        }
    }
    pthread_mutex_unlock(&script_args_lock);
}

KValue kvm_script_args(void) {
    pthread_mutex_lock(&script_args_lock);
    KValue list = dc_array_new((size_t)(script_argc ? script_argc : 1));
    for (int i = 0; i < script_argc; i++) {
        KValue text = dc_string_new(script_args[i]);
        dc_array_push(list, text);
        dc_release(text);
    }
    pthread_mutex_unlock(&script_args_lock);
    return list;
}
