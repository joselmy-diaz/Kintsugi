// Los procesos de vm.run terminan con quien los lanzó (ver parent_watch.h).
#define _GNU_SOURCE
#include "parent_watch.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

// vm.run lo arranca en su propio grupo: aquí solo están él y lo que lanzó.
static void end_group(void) {
    kill(0, SIGKILL);
}

static void* watch(void* arg) {
    struct pollfd parent = { .fd = (int)(intptr_t)arg, .events = POLLIN };
    while (poll(&parent, 1, -1) < 0 && errno == EINTR) { }
    if (parent.revents & POLLIN) end_group();
    return NULL;
}

// No PR_SET_PDEATHSIG: avisa cuando acaba el hilo que lo lanzó, y vm.run se
// puede llamar desde un hilo de trabajo que termina antes.
void parent_watch_start(void) {
    const char* value = getenv("KINTSUGI_RUN_CHILD");
    long pid = value ? strtol(value, NULL, 10) : 0;
    // Lo que lance este proceso no es de vm.run (y su padre es otro).
    unsetenv("KINTSUGI_RUN_CHILD");
    if (pid <= 1) return;
#ifdef SYS_pidfd_open
    int fd = (int)syscall(SYS_pidfd_open, (pid_t)pid, 0);
    if (fd < 0) {
        if (errno == ESRCH) end_group();   // el padre ya no está
        return;                            // un kernel sin pidfd: como antes
    }
    pthread_t thread;
    if (pthread_create(&thread, NULL, watch, (void*)(intptr_t)fd) == 0) pthread_detach(thread);
    else close(fd);
#endif
}
