// Lo que un script instalado pide hacer con otro (daemon.start, stop y
// reload): se apunta aquí y lo hace el hilo principal en su próxima vuelta.
// Quien lo pide no espera: parar un script espera a que nadie lo ejecute, y
// dos que se pararan el uno al otro (o uno a sí mismo) no acabarían nunca.
#define _GNU_SOURCE
#include "interno.h"
#include "logging.h"
#include <string.h>

#define ENCARGOS_MAX 64

typedef struct {
    bool parar;                       // si no, cargar otra vez
    char nombre[KNOMBRE_MAX + 1];
    char quien[KNOMBRE_MAX + 1];      // el script
    char persona[KNOMBRE_MAX + 16];   // quien empezó (kquien_texto)
    unsigned long long entregadas;
} Encargo;

static struct {
    pthread_mutex_t mx;
    Encargo lista[ENCARGOS_MAX];
    size_t  n;
} E = { .mx = PTHREAD_MUTEX_INITIALIZER };

bool kencargo_dejar(const char* quien, const char* persona, unsigned long long entregadas, bool parar, const char* nombre) {
    pthread_mutex_lock(&E.mx);
    bool cabe = E.n < ENCARGOS_MAX;
    if (cabe) {
        Encargo* e = &E.lista[E.n++];
        e->parar = parar;
        e->entregadas = entregadas;
        snprintf(e->nombre, sizeof e->nombre, "%s", nombre);
        snprintf(e->quien, sizeof e->quien, "%s", quien);
        snprintf(e->persona, sizeof e->persona, "%s", persona);
    }
    pthread_mutex_unlock(&E.mx);
    if (cabe) kdemonio_avisar();
    return cabe;
}

// Un módulo que se para a sí mismo aún está contestando la llamada en la que lo
// pidió: se espera a que la entregue (como mucho, KMODULO_LIMITE_MS).
static bool aun_contesta(const Encargo* e) {
    if (strcmp(e->quien, e->nombre) != 0) return false;
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(e->nombre);
    bool si = s && s->modulo.hilo_vivo && atomic_load(&s->modulo.entregadas) == e->entregadas;
    pthread_mutex_unlock(&D.lock);
    return si;
}

void kencargos_atender(void) {
    Encargo ahora[ENCARGOS_MAX];
    size_t n = 0, quedan = 0;
    pthread_mutex_lock(&E.mx);
    for (size_t i = 0; i < E.n; i++) {
        if (aun_contesta(&E.lista[i])) E.lista[quedan++] = E.lista[i];
        else ahora[n++] = E.lista[i];
    }
    E.n = quedan;
    pthread_mutex_unlock(&E.mx);
    for (size_t i = 0; i < n; i++) {
        const Encargo* e = &ahora[i];
        const char* orden = e->parar ? "stop" : "reload";
        char err[256] = "";
        const char* fallo = e->parar ? kscript_detener(e->nombre, err, sizeof err)
                                     : kscript_recargar(e->nombre, err, sizeof err);
        kauditar(e->persona, e->quien, orden, e->nombre, !fallo, fallo ? err : "");
        if (fallo) LOG_WARN("%s %s (requested by %s): %s", orden, e->nombre, e->quien, err);
        else LOG_INFO("%s %s (requested by %s)", orden, e->nombre, e->quien);
    }
}
