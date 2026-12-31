// kintsugid para checks/pairing.py, donde hacen falta dos usuarios (la pasarela y quien
// abre el código) y la prueba solo tiene uno: a un proceso que se llama
// "fake-gateway" se le ve con el uid siguiente al suyo. Es el mismo kintsugid
// (sus mismos objetos), enlazado con --wrap=getsockopt.
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

int __real_getsockopt(int fd, int level, int name, void* value, socklen_t* size);

int __wrap_getsockopt(int fd, int level, int name, void* value, socklen_t* size) {
    int r = __real_getsockopt(fd, level, name, value, size);
    if (r != 0 || level != SOL_SOCKET || name != SO_PEERCRED) return r;
    struct ucred* peer = value;
    char path[64], comm[32] = "";
    snprintf(path, sizeof path, "/proc/%d/comm", (int)peer->pid);
    FILE* f = fopen(path, "re");
    if (f && fgets(comm, sizeof comm, f) && strcmp(comm, "fake-gateway\n") == 0) peer->uid++;
    if (f) fclose(f);
    return r;
}
