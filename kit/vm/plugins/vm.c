// Plugin vm: información, módulos y estado de la VM para los scripts.
//   vm.version()            "1.0.0"
//   vm.info()               {version, api_version, value_model, platform, plugins_dir, in_daemon, jit}
//   vm.modules()            [{name, plugin, functions}]
//   vm.functions("console") [{name, description, args: [{name, type, required}]}] o null
//   vm.has("console.log")   true si la función existe ("print" para una global)
//   vm.state()              {stack_depth, call_depth, pending_waiters, workers, memory_kb, objects, jit_loops...}
//   vm.run(código, opciones) ejecuta código en otro proceso: espera con {ok, output, code, timed_out}
//   vm.memory()             memoria raíz del proceso (root): [{name, type}]
//   vm.memory("nombre")     el valor de root con ese nombre (p. ej. las globales de una VM)
//   vm.memory_set(n, valor) pone un valor en root
// (la memoria de las VMs del demonio: daemon.memory, con permiso de administrador)
// Todo lo lee de kintsugi_vm_api.h, la misma API que pueden usar los plugins en C.
#define _GNU_SOURCE   // pipe2, mkstemps (vm.run)
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "logging.h"

KFN_PLUGIN_NAME("vm");
KFN_PLUGIN_VERSION(KVM_VERSION);
KFN_PLUGIN_DESC("Information, modules and live state of the VM");

KFN_DESC(vm_version) { return "Kintsugi version"; }
KFN_FUN(vm_version) {
    (void)ctx; (void)args; (void)self;
    return dc_string_new(KVM_VERSION);
}

KFN_DESC(vm_info) { return "Fixed data of the VM: version, value model, platform, plugins folder, daemon"; }
KFN_FUN(vm_info) {
    (void)args; (void)self;
    return kvm_info_value(kctx_vm(ctx));
}

KFN_DESC(vm_modules) { return "Loaded modules with their plugin and number of functions"; }
KFN_FUN(vm_modules) {
    (void)ctx; (void)args; (void)self;
    return kvm_modules();
}

KFN_ARGS(vm_functions) {
    Args* a = argsNew(1);
    argAdd(a, "module", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(vm_functions) { return "Functions of a module with description and arguments (null if it does not exist)"; }
KFN_FUN(vm_functions) {
    (void)ctx; (void)self;
    const char* module = kfn_text(args, 0);
    return module ? kvm_functions(module) : KV_NULL;
}

KFN_ARGS(vm_has) {
    Args* a = argsNew(1);
    argAdd(a, "path", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(vm_memory) {
    return "Root memory of this process: vm.memory() = [{name, type}]; vm.memory(\"name\") = that value "
           "(the global variables of a VM, a plugin module...). Not in installed scripts: there use daemon.memory";
}
KFN_FUN(vm_memory) {
    (void)self;
    struct VM* vm = kctx_vm(ctx);
    KValue name = kfn_arg(args, 0);
    if (kv_is_null(name)) return kvm_root_list(vm);
    if (!dc_is_string(name)) {
        LOG_ERROR("vm.memory: the name must be a string");
        return KV_NULL;
    }
    return kvm_root_get(vm, dc_string_chars(name));
}

KFN_ARGS(vm_memory_set) {
    Args* a = argsNew(2);
    argAdd(a, "name", ARG_STR, KV_NULL);
    argAdd(a, "value", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(vm_memory_set) { return "Put a value in the root memory of this process; true if it worked"; }
KFN_FUN(vm_memory_set) {
    (void)self;
    const char* name = kfn_text(args, 0);
    KValue value = kfn_arg(args, 1);
    return kv_bool(name && kvm_root_set(kctx_vm(ctx), name, value));
}

KFN_DESC(vm_has) { return "true if the function exists: vm.has(\"console.log\"), vm.has(\"print\")"; }
KFN_FUN(vm_has) {
    (void)ctx; (void)self;
    return kv_bool(kvm_has(kfn_text(args, 0)));
}

KFN_DESC(vm_state) { return "Live state: stack, calls, waiters, scheduler threads and memory"; }
KFN_FUN(vm_state) {
    (void)args; (void)self;
    return kvm_state_value(kctx_vm(ctx));
}

// ============================================================================
// vm.run(código, opciones): ejecuta código de Kintsugi en otro proceso
// ============================================================================
//
//   let r = await vm.run("console.log(1 + 2);");   // {ok, output, code, timed_out}
//
// El código se escribe en un archivo temporal y lo ejecuta kintsugictl en un
// proceso aparte (su propio grupo): un error o un bucle sin fin no tumban al
// que lo pide. Devuelve una espera: la VM (y la ventana) siguen mientras
// tanto. El servicio de esperas lee la salida (stdout y stderr juntos) cuando
// hay datos; al pasar el plazo se termina el proceso.
//
// Opciones: timeout (segundos, 10), window (false: la ventana se
// abre sin pantalla y se cierra enseguida), dir (carpeta del archivo
// temporal, relativa al script: para que sus rutas ./ valgan; por defecto, la
// temporal del sistema), capture (ruta de un PNG, relativa al script, con lo
// último que dibujó su ventana), file (un .pz que ya existe,
// relativo al script: se ejecuta ese en su sitio, sin código ni temporal).
// No vale en el demonio.

#include "waiter_easy.h"
#include "logging.h"
#include "demonio/cliente.h"
#include "utils/json.h"
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

#define RUN_MAX_OUTPUT (1u << 20)   // se guarda hasta 1 MiB de salida (el resto se lee y se tira)
#define RUN_CHUNK      16384

BEGIN_WAITER_CONTEXT(Run)
    pid_t    pid;
    int      fd;
    char     path[PATH_MAX];
    bool     own_file;    // path es de quien lo pide (option file): no se borra
    uint64_t deadline_ns;
    char*    output;
    size_t   len, cap;
    bool     truncated;
    bool     timed_out;
    bool     finished;
    bool     closed;      // cerró la salida: fd es ya el proceso (run_wait_exit)
    int      code;
END_WAITER_CONTEXT(Run)

// ¿Terminó ya? (flags: 0 espera a que termine). Si otro recogió el proceso
// (SIGCHLD ignorada), no se sabe con qué código: -1, no un 0.
static bool run_exited(RunContext* ctx, int flags) {
    if (ctx->pid <= 0) return true;
    int status = 0;
    pid_t r;
    do r = waitpid(ctx->pid, &status, flags); while (r < 0 && errno == EINTR);
    if (r == 0) return false;
    if (r < 0) ctx->code = -1;
    else ctx->code = WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1);
    ctx->pid = 0;
    ctx->finished = true;
    return true;
}

static void run_kill(RunContext* ctx) {
    if (ctx->pid <= 0) return;
    kill(-ctx->pid, SIGKILL);
    run_exited(ctx, 0);
}

// Cerró la salida pero sigue vivo: el servicio espera en ctx->fd a que termine
// el proceso (un pidfd en su lugar), sin parar las demás esperas.
static bool run_wait_exit(RunContext* ctx) {
    int process = (int)syscall(SYS_pidfd_open, ctx->pid, 0);
    if (process < 0) return false;
    ctx->closed = dup3(process, ctx->fd, O_CLOEXEC) >= 0;
    close(process);
    return ctx->closed;
}

static void run_keep(RunContext* ctx, const char* data, size_t n) {
    if (ctx->len + n > RUN_MAX_OUTPUT) {
        ctx->truncated = true;
        n = RUN_MAX_OUTPUT > ctx->len ? RUN_MAX_OUTPUT - ctx->len : 0;
    }
    if (n == 0) return;
    if (ctx->len + n + 1 > ctx->cap) {
        size_t cap = ctx->cap ? ctx->cap : 4096;
        while (cap < ctx->len + n + 1) cap *= 2;
        char* grown = realloc(ctx->output, cap);
        if (!grown) { ctx->truncated = true; return; }
        ctx->output = grown;
        ctx->cap = cap;
    }
    memcpy(ctx->output + ctx->len, data, n);
    ctx->len += n;
}

WAITER_CHECK(Run) {
    if (ctx->finished) return true;
    char chunk[RUN_CHUNK];
    if (ctx->closed && run_exited(ctx, WNOHANG)) return true;
    for (int round = 0; round < 8 && !ctx->closed; round++) {
        ssize_t n = read(ctx->fd, chunk, sizeof chunk);
        if (n > 0) {
            run_keep(ctx, chunk, (size_t)n);
            continue;
        }
        if (n == 0) {   // fin de la salida: el proceso termina
            if (run_exited(ctx, WNOHANG)) return true;
            if (run_wait_exit(ctx)) break;
            // Núcleo sin pidfd (antes de Linux 5.3): se espera aquí, hasta el plazo.
            while (waiter_now_ns() < ctx->deadline_ns) {
                if (run_exited(ctx, WNOHANG)) return true;
                struct timespec pause = { 0, 2000000L };
                nanosleep(&pause, NULL);
            }
            break;
        }
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            run_kill(ctx);
            return true;
        }
        break;
    }
    if (waiter_now_ns() >= ctx->deadline_ns) {
        ctx->timed_out = true;
        run_kill(ctx);
        return true;
    }
    return false;
}

static void put_text(KValue tree, const char* key, const char* text, size_t len) {
    kfn_put(tree, key, dc_string_new_len(text ? text : "", text ? len : 0));
}

WAITER_COMPLETE(Run) {
    KValue result = dc_tree_new();
    put_text(result, "output", ctx->output, ctx->len);
    dc_dict_put(result, "ok", kv_bool(ctx->finished && !ctx->timed_out && ctx->code == 0));
    dc_dict_put(result, "code", kv_int(ctx->code));
    dc_dict_put(result, "timed_out", kv_bool(ctx->timed_out));
    dc_dict_put(result, "truncated", kv_bool(ctx->truncated));
    return result;
}

WAITER_CLEANUP(Run) {
    run_kill(ctx);   // cancelado o el script terminó antes
    if (ctx->fd >= 0) close(ctx->fd);
    if (ctx->path[0] && !ctx->own_file) {
        unlink(ctx->path);
        char kbc[PATH_MAX + 8];
        snprintf(kbc, sizeof kbc, "%s.kbc", ctx->path);   // lo que deja el compilador
        unlink(kbc);
    }
    free(ctx->output);
}

// El kintsugictl que ejecuta: KINTSUGI_CLI, este mismo programa si lo es, o el del PATH.
static const char* run_program(char* buffer, size_t size) {
    const char* configured = getenv("KINTSUGI_CLI");
    if (configured && *configured) return configured;
    ssize_t n = readlink("/proc/self/exe", buffer, size - 1);
    if (n > 0) {
        buffer[n] = '\0';
        const char* name = strrchr(buffer, '/');
        if (name && strcmp(name + 1, "kintsugictl") == 0) return buffer;
    }
    return "kintsugictl";
}

static bool write_all(int fd, const char* data, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n;
        len -= (size_t)n;
    }
    return true;
}

// Pase del demonio para los hijos (docs/implementation/estres-procesos.md):
// con él heredan los permisos de este proceso sin preguntar a polkit. Se pide
// una vez; "" si este proceso no tiene sesión ni permisos.
static pthread_mutex_t g_pase_mx = PTHREAD_MUTEX_INITIALIZER;
static char g_pase[65];
static bool g_pase_pedido;

static void run_pase(char* out, size_t size) {
    pthread_mutex_lock(&g_pase_mx);
    if (!g_pase_pedido && kcliente_sesion_activa()) {
        g_pase_pedido = true;
        char err[256];
        KValue r = kcliente_sesion_pedir("delegate", 5000, err, sizeof err);
        const char* pase = kv_is_true(dc_dict_get(r, "ok")) ? json_get_string(r, "grant") : NULL;
        if (pase && strlen(pase) == 64) snprintf(g_pase, sizeof g_pase, "%s", pase);
        dc_release(r);
    }
    snprintf(out, size, "%s", g_pase);
    pthread_mutex_unlock(&g_pase_mx);
}

// El código en un archivo temporal de `dir` (ctx->path).
static bool run_write_code(RunContext* ctx, const char* code, const char* dir) {
    snprintf(ctx->path, sizeof ctx->path, "%s/.kintsugi-run-XXXXXX.pz", dir);
    int file = mkstemps(ctx->path, 3);
    if (file < 0) {
        LOG_ERROR("vm.run: cannot create a file in %s: %s", dir, strerror(errno));
        ctx->path[0] = '\0';
        return false;
    }
    bool written = write_all(file, code, strlen(code));
    close(file);
    if (!written) {
        LOG_ERROR("vm.run: cannot write %s", ctx->path);
        return false;
    }
    return true;
}

// Arranca el proceso con ctx->path; false (con el error en el log) si no se pudo.
static bool run_spawn(RunContext* ctx, bool window, const char* capture) {
    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC) != 0) {
        LOG_ERROR("vm.run: pipe: %s", strerror(errno));
        return false;
    }
    // Entorno: el mismo, sin colores. KINTSUGI_RUN_WINDOW
    // (yes o no) y KINTSUGI_RUN_CAPTURE los lee el plugin que abre la ventana: la
    // captura y la entrada grabada de este programa no son para el otro.
    size_t count = 0;
    while (environ[count]) count++;
    const char** env = calloc(count + 8, sizeof *env);
    char capture_env[PATH_MAX + 24];
    char pase[65];
    char grant_env[96] = "";
    run_pase(pase, sizeof pase);
    if (pase[0]) snprintf(grant_env, sizeof grant_env, "KINTSUGI_GRANT=%s", pase);
    if (!env) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return false;
    }
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        if (strncmp(environ[i], "KINTSUGI_RUN_WINDOW=", 20) == 0 ||
            strncmp(environ[i], "KINTSUGI_RUN_CAPTURE=", 21) == 0) continue;
        // El pase propio sustituye al heredado (si no hay propio, se pasa el que llegó).
        if (grant_env[0] && strncmp(environ[i], "KINTSUGI_GRANT=", 15) == 0) continue;
        if (strncmp(environ[i], "KINTSUGI_RUN_CHILD=", 19) == 0) continue;
        env[used++] = environ[i];
    }
    env[used++] = "NO_COLOR=1";
    // Escribe por líneas (si se mata, lo escrito llega) y termina si muere este proceso.
    char child_env[48];
    snprintf(child_env, sizeof child_env, "KINTSUGI_RUN_CHILD=%ld", (long)getpid());
    env[used++] = child_env;
    if (grant_env[0]) env[used++] = grant_env;
    env[used++] = window ? "KINTSUGI_RUN_WINDOW=yes" : "KINTSUGI_RUN_WINDOW=no";
    if (capture) {   // la ventana del programa, en un PNG (su último fotograma)
        snprintf(capture_env, sizeof capture_env, "KINTSUGI_RUN_CAPTURE=%s", capture);
        env[used++] = capture_env;
    }
    env[used] = NULL;

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDERR_FILENO);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setpgroup(&attr, 0);   // su propio grupo: se termina entero
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
    char program_buffer[PATH_MAX];
    const char* program = run_program(program_buffer, sizeof program_buffer);
    char* argv[] = { (char*)program, ctx->path, NULL };
    int error = posix_spawnp(&ctx->pid, program, &actions, &attr, argv, (char* const*)env);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    free(env);
    close(pipe_fds[1]);
    if (error != 0) {
        LOG_ERROR("vm.run: cannot start %s: %s", program, strerror(error));
        ctx->pid = 0;
        close(pipe_fds[0]);
        return false;
    }
    ctx->fd = pipe_fds[0];
    fcntl(ctx->fd, F_SETFL, fcntl(ctx->fd, F_GETFL) | O_NONBLOCK);
    return true;
}

// La ruta de esa opción en `out`, que no cambia si no está. false (y lo dice) si no cabe.
static bool run_path(KContext* ctx, KValue options, const char* name, char out[PATH_MAX]) {
    const char* path = kfn_option_text(options, name);
    if (!path || kvm_path(kctx_vm(ctx), path, out, PATH_MAX)) return true;
    LOG_ERROR("vm.run: %s is too long", name);
    return false;
}

KFN_ARGS(vm_run) {
    Args* a = argsNew(2);
    argAdd(a, "code", ARG_STR, KV_NULL);
    argAdd(a, "options", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(vm_run) {
    return "Runs Kintsugi code in another process: returns a waiter whose result is "
           "{ok, output, code, timed_out} (options: timeout, window, dir, file: run this .pz instead of code, "
           "capture: PNG of its window)";
}
KFN_FUN(vm_run) {
    (void)self;
    struct VM* vm = kctx_vm(ctx);
    if (!kfn_outside_daemon(ctx, "vm.run")) return KV_NULL;
    KValue code = kfn_arg(args, 0);
    KValue options = kfn_arg(args, 1);
    if (!dc_is_string(code)) {
        LOG_ERROR("vm.run: the code must be a string");
        return KV_NULL;
    }
    double timeout = 10.0;
    char dir[PATH_MAX];
    char capture[PATH_MAX] = "";
    char file[PATH_MAX] = "";
    const char* tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s", tmp && *tmp ? tmp : "/tmp");
    KValue seconds = kfn_option(options, "timeout");
    if (kv_is_number(seconds) && kv_to_number(seconds) > 0) timeout = kv_to_number(seconds);
    bool window = kv_is_true(kfn_option(options, "window"));
    // capture: el PNG con la ventana del programa. Las rutas, relativas al script.
    if (!run_path(ctx, options, "capture", capture) || !run_path(ctx, options, "file", file) ||
        !run_path(ctx, options, "dir", dir)) return KV_NULL;
    RunContext* run = WAITER_NEW_CONTEXT(Run);
    if (!run) return KV_NULL;
    run->fd = -1;
    run->code = -1;
    run->deadline_ns = waiter_now_ns() + (uint64_t)(timeout * 1e9);
    WaiterSpec spec = WAITER_SPEC(Run, run, "run");
    // Con descriptor y plazo, el servicio lo revisa al llegar datos y al
    // llegar el plazo. cancel(w) termina el proceso (WAITER_CLEANUP).
    run->own_file = file[0] != '\0';
    if (run->own_file) snprintf(run->path, sizeof run->path, "%s", file);
    if ((run->own_file || run_write_code(run, dc_string_chars(code), dir)) &&
        run_spawn(run, window, capture[0] ? capture : NULL)) {
        spec.deadline_ns = run->deadline_ns;   // y en el plazo exacto, no hasta 1 s después
    } else {
        run->finished = true;   // termina en seguida: {ok: false, code: -1}
        run_keep(run, "vm.run: could not start the program\n", 36);
    }
    return waiter_start_fd(vm, spec, run->finished ? -1 : run->fd);
}
