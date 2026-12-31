// Perfil por opcode: ver profile.h. Solo se compila con KINTSUGI_PROFILE.
#ifdef KINTSUGI_PROFILE
#include "profile.h"
#include "VMInstruction.h"

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#define SAMPLE_US 100

__thread volatile int vm_prof_where __attribute__((tls_model("initial-exec"))) = VM_PROF_OUTSIDE;
__thread uint64_t* vm_prof_counts __attribute__((tls_model("initial-exec")));

// Contadores de cada hilo (se suman al final) y muestras de todo el proceso.
#define MAX_THREADS 256
static uint64_t* g_thread_counts[MAX_THREADS];
static int g_threads;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_samples_dummy;
static _Atomic uint64_t g_samples[VM_PROF_SLOTS];
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static double g_cpu_start;   // CPU del proceso al arrancar el temporizador

// El kernel no siempre respeta SAMPLE_US: el tiempo se reparte según el CPU
// que de verdad se gastó entre el arranque y el final.
static double cpu_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static const char* op_name(int op) {
    switch (op) {
        case OP_PUSH_NULL: return "PUSH_NULL";   case OP_PUSH_OBJ: return "PUSH_OBJ";
        case OP_POP: return "POP";               case OP_DUP2: return "DUP2";
        case OP_ADD: return "ADD";               case OP_SUB: return "SUB";
        case OP_MUL: return "MUL";               case OP_DIV: return "DIV";
        case OP_MOD: return "MOD";               case OP_NEG: return "NEG";
        case OP_NOT: return "NOT";               case OP_EQ: return "EQ";
        case OP_NEQ: return "NEQ";               case OP_LT: return "LT";
        case OP_GT: return "GT";                 case OP_LTE: return "LTE";
        case OP_GTE: return "GTE";               case OP_LOAD_VAR: return "LOAD_VAR";
        case OP_STORE_VAR: return "STORE_VAR";   case OP_DECL_VAR: return "DECL_VAR";
        case OP_CALL: return "CALL";             case OP_MAKE_ARRAY: return "MAKE_ARRAY";
        case OP_GET_INDEX_OR_NULL: return "GET_INDEX_OR_NULL";
        case OP_GET_INDEX: return "GET_INDEX";   case OP_MAKE_OBJECT: return "MAKE_OBJECT";
        case OP_SET_ITEM: return "SET_ITEM";     case OP_FOR: return "FOR";
        case OP_ITER: return "ITER";             case OP_LOAD_LOCAL: return "LOAD_LOCAL";
        case OP_STORE_LOCAL: return "STORE_LOCAL"; case OP_FOR_LOCAL: return "FOR_LOCAL";
        case OP_ENTER: return "ENTER";           case OP_FUNCTIONS: return "FUNCTIONS";
        case OP_POW: return "POW";               case OP_JNZ: return "JNZ";
        case OP_LOAD_FN: return "LOAD_FN";
        case OP_JMP: return "JMP";               case OP_JZ: return "JZ";
        case OP_TRY: return "TRY";               case OP_END_TRY: return "END_TRY";
        case OP_THROW: return "THROW";           case OP_REST: return "REST";
        case OP_JZ_KEEP: return "JZ_KEEP";       case OP_JNZ_KEEP: return "JNZ_KEEP";
        case OP_RETURN: return "RETURN";
        case OP_CLOSURE: return "CLOSURE";       case OP_LOAD_CALLEE: return "LOAD_CALLEE";
        case OP_CALL_METHOD: return "CALL_METHOD";
        case OP_AWAIT: return "AWAIT";
        case OP_CALL_SPREAD: return "CALL_SPREAD";
        case OP_CALL_METHOD_SPREAD: return "CALL_METHOD_SPREAD";
        case VM_PROF_DISPATCH: return "(dispatch)";
        case VM_PROF_OUTSIDE: return "(outside)";
        default: return "?";
    }
}

// SIGPROF llega al hilo que estaba gastando CPU: se anota qué hacía.
static void on_sample(int sig) {
    (void)sig;
    int where = vm_prof_where;
    if (where < 0 || where >= VM_PROF_SLOTS) where = VM_PROF_OUTSIDE;
    atomic_fetch_add_explicit(&g_samples[where], 1, memory_order_relaxed);
}

static uint64_t total_count(int op) {
    uint64_t c = 0;
    for (int t = 0; t < g_threads; t++) c += g_thread_counts[t][op];
    return c;
}

static int by_samples(const void* a, const void* b) {
    uint64_t x = g_samples[*(const int*)a], y = g_samples[*(const int*)b];
    return x < y ? 1 : x > y ? -1 : 0;
}

static void dump(void) {
    struct itimerval off = {0};
    setitimer(ITIMER_PROF, &off, NULL);
    const char* path = getenv("KINTSUGI_PROFILE_OUT");
    FILE* out = path ? fopen(path, "w") : stderr;
    if (!out) out = stderr;

    pthread_mutex_lock(&g_lock);
    uint64_t instructions = 0, samples = 0, in_vm = 0;
    int slots[VM_PROF_SLOTS], n = 0;
    for (int i = 0; i < VM_PROF_SLOTS; i++) {
        uint64_t c = i < 256 ? total_count(i) : 0;
        instructions += c;
        samples += g_samples[i];
        if (i != VM_PROF_OUTSIDE) in_vm += g_samples[i];
        if (c || g_samples[i]) slots[n++] = i;
    }
    qsort(slots, (size_t)n, sizeof slots[0], by_samples);
    double ms = cpu_ms() - g_cpu_start;
    double per_sample = samples ? ms / samples : 0;   // ms de CPU por muestra
    double vm_ms = in_vm * per_sample;
    fprintf(out, "# Kintsugi profile: %llu instructions; %.0f ms of CPU (%llu samples), %.0f ms in the executor "
                 "(%.1f ns per instruction)\n",
            (unsigned long long)instructions, ms, (unsigned long long)samples, vm_ms,
            instructions ? vm_ms * 1e6 / instructions : 0.0);
    fprintf(out, "%-12s %12s %7s %8s %8s\n", "opcode", "count", "count%", "time%", "ns/op");
    for (int k = 0; k < n; k++) {
        int i = slots[k];
        uint64_t c = i < 256 ? total_count(i) : 0;
        double t = samples ? 100.0 * g_samples[i] / samples : 0;
        if (c)
            fprintf(out, "%-12s %12llu %6.1f%% %7.1f%% %8.1f\n", op_name(i), (unsigned long long)c,
                    instructions ? 100.0 * c / instructions : 0, t,
                    g_samples[i] * per_sample * 1e6 / c);
        else
            fprintf(out, "%-12s %12s %7s %7.1f%% %8s\n", op_name(i), "-", "-", t, "-");
    }
    pthread_mutex_unlock(&g_lock);
    if (out != stderr) fclose(out);
}

static void start(void) {
    struct sigaction sa = {0};
    sa.sa_handler = on_sample;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, NULL);
    struct itimerval it = { { 0, SAMPLE_US }, { 0, SAMPLE_US } };
    setitimer(ITIMER_PROF, &it, NULL);
    g_cpu_start = cpu_ms();
    atexit(dump);
    (void)g_samples_dummy;
}

void vm_profile_thread_init(void) {
    pthread_once(&g_once, start);
    uint64_t* counts = calloc(256, sizeof *counts);
    pthread_mutex_lock(&g_lock);
    if (counts && g_threads < MAX_THREADS) g_thread_counts[g_threads++] = counts;
    pthread_mutex_unlock(&g_lock);
    static uint64_t spare[256];   // sin memoria: se cuenta en un sitio compartido
    vm_prof_counts = counts ? counts : spare;
}
#endif
