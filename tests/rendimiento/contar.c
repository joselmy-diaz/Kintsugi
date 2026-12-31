// contar PROGRAMA ARGS...: instrucciones y ciclos (solo usuario) del programa
// y sus hijos, con perf_event_open (sin valgrind ni perf). Escribe
// "instrucciones ciclos". Lo compila y usa ciclos.sh.
//
// En una CPU híbrida (núcleos P y E) cada tipo de núcleo tiene sus propios
// contadores: hay que fijar el proceso a un tipo (ciclos.sh usa taskset).
#define _GNU_SOURCE
#include <linux/perf_event.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

static int abrir(uint64_t config, pid_t pid) {
    struct perf_event_attr a;
    memset(&a, 0, sizeof a);
    a.size = sizeof a;
    a.type = PERF_TYPE_HARDWARE;
    a.config = config;
    a.disabled = 1;
    a.exclude_kernel = 1;
    a.exclude_hv = 1;
    a.inherit = 1;
    a.enable_on_exec = 1;
    return (int)syscall(SYS_perf_event_open, &a, pid, -1, -1, 0);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    int go[2];
    if (pipe(go) != 0) return 2;
    pid_t pid = fork();
    if (pid == 0) {
        char c;
        close(go[1]);
        if (read(go[0], &c, 1) != 1) _exit(2);
        int null = open("/dev/null", 1);
        dup2(null, 1);
        execvp(argv[1], argv + 1);
        _exit(127);
    }
    close(go[0]);
    int fi = abrir(PERF_COUNT_HW_INSTRUCTIONS, pid);
    int fc = abrir(PERF_COUNT_HW_CPU_CYCLES, pid);
    if (fi < 0 || fc < 0) { perror("perf_event_open"); return 2; }
    if (write(go[1], "x", 1) != 1) return 2;
    int status;
    waitpid(pid, &status, 0);
    uint64_t i = 0, c = 0;
    if (read(fi, &i, sizeof i) != sizeof i || read(fc, &c, sizeof c) != sizeof c) return 2;
    printf("%llu %llu\n", (unsigned long long)i, (unsigned long long)c);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
