// ctl.confined: ejecuta un .kbc en otro proceso que solo ve unas carpetas
// (kintsugictl module, ctl/module.pz). Lo limita el núcleo de Linux (Landlock), no
// la VM: vale para todo lo que haga ese proceso, y ni ".." ni un enlace
// simbólico salen de ahí. Sin Landlock no se ejecuta.
#define _GNU_SOURCE
#include "confine.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/landlock.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include "plugin_info.h"

// Las cabeceras de un sistema antiguo no traen los derechos de después.
#ifndef LANDLOCK_ACCESS_FS_REFER
#define LANDLOCK_ACCESS_FS_REFER (1ULL << 13)
#endif
#ifndef LANDLOCK_ACCESS_FS_TRUNCATE
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
#endif

#define FS_READ (LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR)
#define FS_WRITE (LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE | \
                  LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG)
#define FS_NEVER (LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_MAKE_FIFO | \
                  LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_SYM)

// struct landlock_ruleset_attr entera, aunque la cabecera sea antigua.
typedef struct { uint64_t fs, net, scoped; } Ruleset;

static bool allow(int rules, const char* path, uint64_t access, bool needed) {
    int fd = open(path, O_PATH | O_CLOEXEC);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) != 0) {
        if (fd >= 0) close(fd);
        if (needed) fprintf(stderr, "❌ %s: %s\n", path, strerror(errno));
        return !needed;
    }
    // Sobre un archivo solo valen los derechos de archivo.
    if (!S_ISDIR(info.st_mode)) access &= LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_TRUNCATE;
    struct landlock_path_beneath_attr rule = { .allowed_access = access, .parent_fd = fd };
    bool ok = syscall(SYS_landlock_add_rule, rules, LANDLOCK_RULE_PATH_BENEATH, &rule, 0) == 0;
    if (!ok) fprintf(stderr, "❌ could not limit the module to %s: %s\n", path, strerror(errno));
    close(fd);
    return ok;
}

// Lo que se deja: las carpetas dadas y, para leer, lo que kintsugictl necesita
// para arrancar (bibliotecas y plugins). -1, y lo dice, si no se puede.
static int make_rules(const char* self, const char* program, KValue read, KValue write) {
    int abi = (int)syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 1) {
        fprintf(stderr, "❌ this system cannot limit a module to its folders (Landlock is off or the kernel is older than 5.13)\n");
        return -1;
    }
    uint64_t writing = FS_WRITE | (abi >= 2 ? LANDLOCK_ACCESS_FS_REFER : 0) | (abi >= 3 ? LANDLOCK_ACCESS_FS_TRUNCATE : 0);
    Ruleset all = { .fs = FS_READ | writing | FS_NEVER };
    size_t size = sizeof all.fs;
    if (abi >= 4) {   // ni conexiones TCP
        all.net = 3;
        size = offsetof(Ruleset, scoped);
    }
    if (abi >= 6) {   // ni sockets abstractos ni señales a otros procesos
        all.scoped = 3;
        size = sizeof all;
    }
    if (abi >= 9) all.fs |= 1ULL << 16;   // ni los sockets del sistema (D-Bus...)
    int rules = (int)syscall(SYS_landlock_create_ruleset, &all, size, 0);
    if (rules < 0) {
        fprintf(stderr, "❌ could not limit the module to its folders: %s\n", strerror(errno));
        return -1;
    }
    static const char* const SYSTEM[] = { "/usr", "/lib", "/lib64", "/etc/ld.so.cache", "/etc/ld.so.preload", "/etc/localtime",
                                          "/proc/self", "/dev/urandom", NULL };
    bool ok = allow(rules, self, LANDLOCK_ACCESS_FS_READ_FILE, true) && allow(rules, program, LANDLOCK_ACCESS_FS_READ_FILE, true) &&
              allow(rules, "/dev/null", LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE, false);
    char map[PATH_MAX + 8];
    snprintf(map, sizeof map, "%s.map", program);
    ok = ok && allow(rules, map, LANDLOCK_ACCESS_FS_READ_FILE, false);
    // Una carpeta de compilación: las bibliotecas de Kintsugi están junto al programa.
    char beside[PATH_MAX + 16];
    snprintf(beside, sizeof beside, "%.*s/kit", (int)(strrchr(self, '/') - self), self);
    ok = ok && allow(rules, beside, FS_READ, false);
    for (size_t i = 0; ok && SYSTEM[i]; i++) ok = allow(rules, SYSTEM[i], FS_READ, false);
    for (size_t i = 0; ok && i < plugin_dir_count(); i++) ok = allow(rules, plugin_dir(i), FS_READ, false);
    for (uint32_t i = 0; ok && dc_is_array(read) && i < dc_array_len(read); i++)
        ok = allow(rules, dc_string_chars(dc_array_get(read, i)), FS_READ, true);
    for (uint32_t i = 0; ok && dc_is_array(write) && i < dc_array_len(write); i++)
        ok = allow(rules, dc_string_chars(dc_array_get(write, i)), FS_READ | writing, true);
    if (ok) return rules;
    close(rules);
    return -1;
}

static bool only_texts(KValue list) {
    if (kv_is_null(list)) return true;
    if (!dc_is_array(list)) return false;
    for (uint32_t i = 0; i < dc_array_len(list); i++)
        if (!dc_is_string(dc_array_get(list, i))) return false;
    return true;
}

// ---------------------------------------------------------------- las llamadas

static bool send_line(FILE* to, const char* text, size_t len) {
    return fwrite(text, 1, len, to) == len && (len && text[len - 1] == '\n' ? true : fputc('\n', to) != EOF);
}

// Lo que da `between` (kintsugictl module) para eso; KV_NULL si no es un texto.
static KValue ask(const Between* b, const char* what, const char* text) {
    KValue args[2] = { dc_string_new(what), text ? dc_string_new(text) : KV_NULL };
    KValue said = vm_call(b->vm, b->function, args, 2);
    dc_release(args[0]);
    dc_release(args[1]);
    if (dc_is_string(said)) return said;
    dc_release(said);
    return KV_NULL;
}

// Pasa las llamadas de nuestra entrada al módulo y sus respuestas a nuestra salida,
// hasta que acabe uno de los dos.
static void carry(const Between* b, FILE* to, FILE* from) {
    size_t mark = strlen(b->mark), cap = 0;
    char* line = NULL;
    bool open = true;
    for (bool calling = false; open; calling = true) {   // antes de la primera llamada dice que está listo
        if (calling) {
            ssize_t n = getline(&line, &cap, stdin);
            if (n <= 0) break;
            char* call = strchr(line, '\t');   // quién, un tabulador y la llamada
            if (!call) continue;
            *call++ = '\0';
            KValue who = ask(b, "call", line);
            open = !kv_is_null(who) && send_line(to, dc_string_chars(who), dc_string_len(who)) &&
                   send_line(to, call, (size_t)(line + n - call)) && fflush(to) == 0;
            dc_release(who);
        }
        for (bool answered = false; open && !answered;) {
            ssize_t n = getline(&line, &cap, from);
            if (n <= 0) { open = false; break; }
            bool ours = strncmp(line, b->mark, mark) == 0;
            if (ours && line[mark] == '?') {
                KValue said = ask(b, "ask", line + mark + 1);
                open = !kv_is_null(said) && send_line(to, dc_string_chars(said), dc_string_len(said)) && fflush(to) == 0;
                dc_release(said);
                continue;
            }
            size_t skip = 0;
            if (ours && calling) {
                KValue before = ask(b, "end", NULL);
                if (!kv_is_null(before)) {
                    printf("%s%s", b->mark, dc_string_chars(before));
                    skip = mark;
                }
                dc_release(before);
            }
            open = send_line(stdout, line + skip, (size_t)n - skip) && fflush(stdout) == 0;
            answered = ours;
        }
    }
    free(line);
}

int ctl_confined(const char* program, const char* folder, const char* plugins, KValue read, KValue write, const Between* between) {
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0 || !only_texts(read) || !only_texts(write)) return 1;
    self[n] = '\0';
    int rules = plugins ? make_rules(self, program, read, write) : -1;
    if (plugins && rules < 0) return 1;
    int in[2] = { -1, -1 }, out[2] = { -1, -1 };
    if (pipe2(in, O_CLOEXEC) != 0 || pipe2(out, O_CLOEXEC) != 0) {
        if (plugins) close(rules);
        if (in[0] >= 0) { close(in[0]); close(in[1]); }
        return 1;
    }
    char* args[] = { self, (char*)program, NULL };
    // Antes de fork: después, en un proceso con hilos, no se puede reservar memoria.
    if (plugins) setenv("KINTSUGI_ONLY_PLUGINS", plugins, 1);
    setenv("KINTSUGI_APP_DIR", folder, 1);
    unsetenv("KINTSUGI_CTL_DIR");
    unsetenv("KINTSUGI_REMOTE");
    unsetenv("KINTSUGI_REMOTE_TOKEN");
    fflush(NULL);
    pid_t parent = getpid(), pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(1);
        if (dup2(in[0], STDIN_FILENO) < 0 || dup2(out[1], STDOUT_FILENO) < 0) _exit(126);
        // Uno del equipo puede pedir la contraseña (pkexec): sin NO_NEW_PRIVS.
        if (plugins && (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || syscall(SYS_landlock_restrict_self, rules, 0) != 0)) _exit(126);
        execv(self, args);
        _exit(127);
    }
    if (plugins) close(rules);
    close(in[0]);
    close(out[1]);
    unsetenv("KINTSUGI_ONLY_PLUGINS");
    unsetenv("KINTSUGI_APP_DIR");
    FILE *to = fdopen(in[1], "w"), *from = fdopen(out[0], "r");
    void (*before)(int) = signal(SIGPIPE, SIG_IGN);   // si el módulo muere, lo dirá su salida
    if (pid > 0 && to && from) carry(between, to, from);
    if (to) fclose(to); else close(in[1]);            // al acabarse su entrada termina
    if (from) fclose(from); else close(out[0]);
    signal(SIGPIPE, before);
    int status = 0;
    while (pid > 0 && waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (pid < 0 || !WIFEXITED(status)) return 1;
    if (WEXITSTATUS(status) >= 126) fprintf(stderr, "❌ could not start the module limited to its folders\n");
    return WEXITSTATUS(status);
}
