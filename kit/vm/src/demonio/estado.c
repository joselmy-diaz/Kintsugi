// El estado que comparten las piezas del demonio (interno.h) y cómo se busca un
// script en él. No depende de ninguna otra pieza.
#define _GNU_SOURCE
#include "interno.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

KDemonio D = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .despertar = { -1, -1 },
    .aut = { -1, -1 },
    .ino_fd = -1,
    .srv_fd = -1,
};

long long kahora_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void kdemonio_avisar(void) {
    if (D.despertar[1] < 0) return;
    char c = 'a';
    ssize_t n;
    do n = write(D.despertar[1], &c, 1); while (n < 0 && errno == EINTR);
}

void kdemonio_parar(void) {
    atomic_store(&D.parar, true);
    int fd = D.despertar[1];
    if (fd >= 0) {
        char c = 'p';
        (void)!write(fd, &c, 1);   // async-signal-safe
    }
}

// ============================================================================
// Scripts instalados (con D.lock puesto)
// ============================================================================

const char* kscript_estado_texto(KScriptEstado e) {
    switch (e) {
        case KS_EJECUTANDO: return "running";
        case KS_ESPERANDO: return "waiting";
        case KS_TERMINADO: return "finished";
        case KS_ERROR: return "error";
        case KS_DETENIDO: return "stopped";
        case KS_TOKEN_NO_VALIDO: return "invalid_token";
        case KS_SIRVIENDO: return "serving";
        case KS_APP: return "app";
    }
    return "?";
}

KScript* kscript_buscar(const char* nombre) {
    for (size_t i = 0; i < D.n_scripts; i++)
        if (strcmp(D.scripts[i]->nombre, nombre) == 0) return D.scripts[i];
    return NULL;
}

KScript* kscript_de_vm(struct VM* vm) {
    if (!vm) return NULL;
    for (size_t i = 0; i < D.n_scripts; i++)
        if (D.scripts[i]->vm == vm) return D.scripts[i];
    return NULL;
}
