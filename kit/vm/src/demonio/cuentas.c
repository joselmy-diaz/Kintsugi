// Las cuentas de Linux de las personas (demonio/cuentas.h). Lo usan el demonio, el instalador y el plugin `admin`.
#define _GNU_SOURCE
#include "demonio/cuentas.h"
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UID_MIN 1000
#define UID_MAX_PERSONA 60000

// Los grupos que no dan más que el sonido, la pantalla y la impresora. Una lista de los que sí se admiten, y no
// de los peligrosos (docker, disk, kvm...): el que no se conoce cuenta como peligroso.
static const char* const INOFENSIVOS[] = { "users", "audio", "video", "lp", "scanner" };

bool kcuenta_nombre_vale(const char* nombre) {
    size_t n = nombre ? strlen(nombre) : 0;
    if (n == 0 || n >= KACCESO_CUENTA_MAX || !((nombre[0] >= 'a' && nombre[0] <= 'z') || nombre[0] == '_')) return false;
    return strspn(nombre, "abcdefghijklmnopqrstuvwxyz0123456789_-") == n;
}

void kcuentas_sistema(const KRutas* r, char out[PATH_MAX]) {
    out[0] = '\0';
    if (r->prueba) snprintf(out, PATH_MAX, "%.*s/root", PATH_MAX - 8, r->datos);
}

static FILE* abrir(const KRutas* r, const char* archivo) {
    char base[PATH_MAX], ruta[PATH_MAX + 32];
    kcuentas_sistema(r, base);
    snprintf(ruta, sizeof ruta, "%s/etc/%s", base, archivo);
    return fopen(ruta, "re");
}

static bool es_admin(const char* grupo) { return !strcmp(grupo, "wheel") || !strcmp(grupo, "sudo"); }

static bool inofensivo(const char* grupo) {
    for (size_t i = 0; i < sizeof INOFENSIVOS / sizeof *INOFENSIVOS; i++)
        if (!strcmp(grupo, INOFENSIVOS[i])) return true;
    return false;
}

size_t kcuentas_leer(const KRutas* r, const KAcceso* a, KCuenta* out, size_t max) {
    size_t n = 0;
    gid_t* principal = calloc(max ? max : 1, sizeof *principal);
    FILE* f = principal ? abrir(r, "passwd") : NULL;
    for (struct passwd* p; f && n < max && (p = fgetpwent(f));) {
        if (p->pw_uid < UID_MIN || p->pw_uid > UID_MAX_PERSONA || !kcuenta_nombre_vale(p->pw_name)) continue;
        KCuenta* c = &out[n];
        *c = (KCuenta){ .uid = p->pw_uid, .corriente = true };
        snprintf(c->nombre, sizeof c->nombre, "%s", p->pw_name);
        // Lo que va tras la primera coma son el despacho y los teléfonos.
        const char* completo = p->pw_gecos ? p->pw_gecos : "";
        size_t largo = strcspn(completo, ",");
        if (largo < sizeof c->completo) snprintf(c->completo, sizeof c->completo, "%.*s", (int)largo, completo);
        c->apagada = a && kacceso_cuenta_apagada(a, c->nombre);
        principal[n++] = p->pw_gid;
    }
    if (f) fclose(f);
    f = n ? abrir(r, "group") : NULL;
    bool leido = f != NULL;
    for (struct group* g; f && (g = fgetgrent(f));)
        for (size_t i = 0; i < n; i++) {
            bool suyo = principal[i] == g->gr_gid, esta = suyo;
            for (char** m = g->gr_mem; !esta && *m; m++) esta = !strcmp(*m, out[i].nombre);
            if (!esta) continue;
            if (es_admin(g->gr_name)) out[i].administra = true;
            // El propio, que se llama como ella, no da nada.
            if (!inofensivo(g->gr_name) && !(suyo && !strcmp(g->gr_name, out[i].nombre))) out[i].corriente = false;
        }
    if (f) fclose(f);
    if (!leido) for (size_t i = 0; i < n; i++) out[i].corriente = false;
    free(principal);
    return n;
}

const char* kcuentas_grupo_admin(const KRutas* r) {
    bool wheel = false, sudo = false;
    FILE* f = abrir(r, "group");
    for (struct group* g; f && (g = fgetgrent(f));) {
        wheel |= !strcmp(g->gr_name, "wheel");
        sudo |= !strcmp(g->gr_name, "sudo");
    }
    if (f) fclose(f);
    return wheel ? "wheel" : sudo ? "sudo" : "";
}

void kcuentas_json(const KRutas* r, const KAcceso* a, JsonBuf* b) {
    KCuenta* todas = calloc(KCUENTAS_MAX, sizeof *todas);
    size_t n = todas ? kcuentas_leer(r, a, todas, KCUENTAS_MAX) : 0;
    json_buf_puts(b, "[");
    for (size_t i = 0; i < n; i++) {
        json_buf_puts(b, i ? ",{\"name\":" : "{\"name\":");
        json_put_string(b, todas[i].nombre);
        json_buf_puts(b, ",\"full_name\":");
        json_put_string(b, todas[i].completo);
        json_buf_printf(b, ",\"admin\":%s,\"ordinary\":%s,\"locked\":%s}", todas[i].administra ? "true" : "false",
                        todas[i].corriente ? "true" : "false", todas[i].apagada ? "true" : "false");
    }
    json_buf_puts(b, "]");
    free(todas);
}
