// access.json: lo leen el demonio y kintsugi-installer (que corre como root). Lo
// que se acepta tiene que poder escribirse y leerse igual, caber en una conexión
// y aguantar los cambios que hace el instalador.
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "DataCore.h"
#include "demonio/acceso.h"

#define SIEMPRE(x) do { if (!(x)) abort(); } while (0)

static void mirar(const KAcceso* a) {
    for (size_t i = 0; i < a->n_personas; i++) {
        KPermiso todos[KPERMISOS_MAX];
        size_t n = 0;
        SIEMPRE(kacceso_permisos(a, &a->personas[i], todos, &n) && n <= KPERMISOS_MAX);
        for (size_t j = 0; j < n; j++) SIEMPRE(strncmp(todos[j].permiso, "memory.", 7) != 0);
        SIEMPRE(kacceso_persona(a, a->personas[i].nombre) == &a->personas[i]);   // ningún nombre dos veces
    }
}

// Lo escribe y lo lee: tiene que valer y tener lo mismo.
static void otra_vez(const KAcceso* a) {
    char err[256];
    char* json = kacceso_json(a);
    KAcceso b;
    SIEMPRE(json && kacceso_leer(json, strlen(json), &b, err, sizeof err));
    SIEMPRE(b.serie == a->serie && b.n_grupos == a->n_grupos && b.n_personas == a->n_personas && b.n_cambios == a->n_cambios && b.n_carpetas == a->n_carpetas);
    SIEMPRE(b.n_apagadas == a->n_apagadas && b.usuarios_remotos == a->usuarios_remotos);
    for (size_t i = 0; i < a->n_carpetas; i++) {
        const KCompartida* s = kacceso_carpeta(&b, a->carpetas[i].carpeta);
        SIEMPRE(s && strcmp(s->carpeta, a->carpetas[i].carpeta) == 0 && s->escribir == a->carpetas[i].escribir);
    }
    for (size_t i = 0; i < a->n_personas; i++) {
        const KPersona *p = &a->personas[i], *q = kacceso_persona(&b, p->nombre);
        SIEMPRE(q && q->activa == p->activa && q->n_grupos == p->n_grupos && q->permisos.n == p->permisos.n);
    }
    mirar(&b);
    kacceso_liberar(&b);
    free(json);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static int iniciado = 0;
    if (!iniciado) {
        dc_init();
        iniciado = 1;
    }
    KAcceso a;
    char err[256];
    if (!kacceso_leer((const char*)data, size, &a, err, sizeof err)) {
        SIEMPRE(!a.personas && !a.grupos);
        return 0;
    }
    mirar(&a);
    otra_vez(&a);
    // Quitar siempre se puede, y lo que queda sigue valiendo.
    if (a.n_grupos) SIEMPRE(kacceso_quitar_grupo(&a, a.grupos[size % a.n_grupos].nombre, err, sizeof err));
    if (a.n_personas > 1) SIEMPRE(kacceso_quitar(&a, a.personas[size % a.n_personas].nombre));
    kacceso_anotar(&a, "now", "fuzz", "access.remove", "x");
    mirar(&a);
    otra_vez(&a);
    kacceso_liberar(&a);
    return 0;
}
