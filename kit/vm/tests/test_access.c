// access.json (demonio/acceso.h): qué puede cada equipo, sus grupos y sus límites.
#include "DataCore.h"
#include "demonio/acceso.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
static char err[320];

static void check(const char* what, bool ok) {
    if (ok) return;
    printf("FAIL %s (err: \"%s\")\n", what, err);
    fails++;
}

static bool says(const char* text) {
    return strstr(err, text) != NULL;
}

// n permisos distintos desde el número `from`.
static KPermiso* many(size_t from, size_t n) {
    KPermiso* p = calloc(n ? n : 1, sizeof *p);
    if (!p) abort();
    for (size_t i = 0; i < n; i++) {
        snprintf(p[i].permiso, sizeof p[i].permiso, "state.read");
        snprintf(p[i].alcance, sizeof p[i].alcance, "k%zu.*", from + i);
    }
    return p;
}

static bool put(KAcceso* a, const char* name, size_t from, size_t n) {
    KPermiso* p = many(from, n);
    bool ok = kacceso_poner(a, name, p, n, err, sizeof err);
    free(p);
    return ok;
}

static bool put_group(KAcceso* a, const char* name, size_t from, size_t n) {
    KPermiso* p = many(from, n);
    bool ok = kacceso_poner_grupo(a, name, p, n, err, sizeof err);
    free(p);
    return ok;
}

static bool join(KAcceso* a, const char* name, const char* const* groups, size_t n) {
    return kacceso_poner_grupos(a, name, groups, n, err, sizeof err);
}

static size_t total(const KAcceso* a, const char* name) {
    KPermiso all[KPERMISOS_MAX];
    size_t n = 0;
    const KPersona* p = kacceso_persona(a, name);
    return p && kacceso_permisos(a, p, all, &n) ? n : 9999;
}

static bool read_text(const char* text, KAcceso* a) {
    err[0] = '\0';
    return kacceso_leer(text, strlen(text), a, err, sizeof err);
}

static bool same_list(const KPermisos* x, const KPermisos* y) {
    if (x->n != y->n) return false;
    for (size_t i = 0; i < x->n; i++)
        if (strcmp(x->lista[i].permiso, y->lista[i].permiso) || strcmp(x->lista[i].alcance, y->lista[i].alcance)) return false;
    return true;
}

// Lo mismo, sin mirar el orden de personas y grupos (el de un diccionario no se guarda).
static bool same(const KAcceso* x, const KAcceso* y) {
    if (x->serie != y->serie || x->n_grupos != y->n_grupos || x->n_personas != y->n_personas ||
        x->n_cambios != y->n_cambios || x->n_carpetas != y->n_carpetas) return false;
    for (size_t i = 0; i < x->n_carpetas; i++) {
        const KCompartida *s = &x->carpetas[i], *t = kacceso_carpeta(y, s->carpeta);
        if (!t || strcmp(s->carpeta, t->carpeta) || s->escribir != t->escribir || s->ocultos != t->ocultos) return false;
    }
    for (size_t i = 0; i < x->n_grupos; i++) {
        const KGrupo* g = kacceso_grupo(y, x->grupos[i].nombre);
        if (!g || !same_list(&g->permisos, &x->grupos[i].permisos)) return false;
    }
    for (size_t i = 0; i < x->n_personas; i++) {
        const KPersona *p = &x->personas[i], *q = kacceso_persona(y, p->nombre);
        if (!q || q->activa != p->activa || q->n_grupos != p->n_grupos || !same_list(&q->permisos, &p->permisos)) return false;
        for (size_t j = 0; j < p->n_grupos; j++)
            if (strcmp(p->grupos[j], q->grupos[j])) return false;
    }
    for (size_t i = 0; i < x->n_cambios; i++) {
        const KCambio *c = &x->cambios[i], *d = &y->cambios[i];
        if (c->serie != d->serie || strcmp(c->hora, d->hora) || strcmp(c->por, d->por) || strcmp(c->accion, d->accion) ||
            strcmp(c->objetivo, d->objetivo)) return false;
    }
    return true;
}

static bool round_trip(const KAcceso* a) {
    char* json = kacceso_json(a);
    KAcceso b;
    bool ok = json && read_text(json, &b);
    if (ok) {
        ok = same(a, &b);
        kacceso_liberar(&b);
    }
    free(json);
    return ok;
}

static void lists(void) {
    KAcceso a = { 0 };
    check("an empty one", round_trip(&a));
    check("a computer", put(&a, "laptop", 0, 3) && kacceso_persona(&a, "laptop")->activa && total(&a, "laptop") == 3);
    check("groups", put_group(&a, "one", 2, 3) && put_group(&a, "two", 100, 1));
    const char* both[] = { "one", "two", "one" };
    check("join, once each", join(&a, "laptop", both, 3) && kacceso_persona(&a, "laptop")->n_grupos == 2);
    check("a repeated permission counts once", total(&a, "laptop") == 6);   // k0 k1 k2 + k3 k4 + k100
    KPermiso twice[2] = { { "state.read", "x" }, { "state.read", "x" } };
    check("repeated in its own list", kacceso_poner(&a, "twice", twice, 2, err, sizeof err) && total(&a, "twice") == 1);
    check("a new list keeps its groups and its switch",
          kacceso_encender(&a, "laptop", false, err, sizeof err) && put(&a, "laptop", 0, 1) &&
              !kacceso_persona(&a, "laptop")->activa && kacceso_persona(&a, "laptop")->n_grupos == 2);
    kacceso_anotar(&a, "2026-12-27T10:00:00", "ana \"x\"\n", "access.add", "laptop");
    check("reading what was written gives the same", round_trip(&a));
    check("changing a group changes who is in it", put_group(&a, "two", 200, 5) && total(&a, "laptop") == 9);
    check("remove a group", kacceso_quitar_grupo(&a, "one", err, sizeof err) && !kacceso_grupo(&a, "one") &&
          kacceso_persona(&a, "laptop")->n_grupos == 1 && !strcmp(kacceso_persona(&a, "laptop")->grupos[0], "two") &&
          total(&a, "laptop") == 6);
    check("a group that is not there", !kacceso_quitar_grupo(&a, "one", err, sizeof err) && says("no group called"));
    check("and what is left is still good", round_trip(&a));
    check("remove a computer", kacceso_quitar(&a, "laptop") && !kacceso_quitar(&a, "laptop") && kacceso_persona(&a, "twice"));
    check("switch of nobody", !kacceso_encender(&a, "laptop", true, err, sizeof err) && says("no computer called"));
    kacceso_liberar(&a);
}

static void refused(void) {
    static const char* const MEMORY[] = { "memory.read", "memory.write" };
    for (size_t i = 0; i < 2; i++) {
        KAcceso a = { 0 };
        KPermiso p = { .alcance = "*" };
        snprintf(p.permiso, sizeof p.permiso, "%s", MEMORY[i]);
        check("memory for a computer", !kacceso_poner(&a, "x", &p, 1, err, sizeof err) && says("cannot be given"));
        check("memory for a group", !kacceso_poner_grupo(&a, "x", &p, 1, err, sizeof err) && says("cannot be given"));
        kacceso_liberar(&a);
    }
    KAcceso a = { 0 };
    KPermiso all = { "admin", "" }, scoped = { "admin", "*" };
    check("admin takes no scope", !kacceso_poner(&a, "x", &scoped, 1, err, sizeof err) && says("no scope"));
    kacceso_liberar(&a);
    memset(&a, 0, sizeof a);
    check("admin for a group", kacceso_poner_grupo(&a, "bosses", &all, 1, err, sizeof err) && round_trip(&a));
    check("admin is everything", kpermiso_cubre(&all, 1, "scripts.control", "x") && kpermiso_cubre(&all, 1, "shares.write", "/srv/x") &&
          kpermiso_cubre(&all, 1, "state.delete", "a.b") && kpermiso_cubre(&all, 1, "system.view", NULL));
    check("but the memory of the scripts", !kpermiso_cubre(&all, 1, "memory.read", "x") && !kpermiso_cubre(&all, 1, "memory.write", "x"));
    check("and no script can have it", !kpermiso_valido("admin", "", err, sizeof err) && says("other computers"));
    KPermiso odd = { "fly", "*" };
    check("a permission that does not exist", !kacceso_poner(&a, "x", &odd, 1, err, sizeof err));
    check("names", !put(&a, "", 0, 0) && !put(&a, "../x", 0, 0) && !put(&a, "Ana", 0, 0) && !put_group(&a, "a b", 0, 0));
    kacceso_liberar(&a);
}

static void limits(void) {
    KAcceso a = { 0 };
    check("64 permissions", put(&a, "full", 0, KPERMISOS_MAX) && total(&a, "full") == KPERMISOS_MAX && round_trip(&a));
    check("not 65", !put(&a, "full", 0, KPERMISOS_MAX + 1) && says("too many permissions"));
    kacceso_liberar(&a);

    // La suma con los grupos, por cada lado por el que puede crecer.
    const char* g[] = { "g" };
    check("40 + 24 fit", put(&a, "x", 0, 40) && put_group(&a, "g", 40, 24) && join(&a, "x", g, 1) && total(&a, "x") == 64);
    check("a group that grows too much", !put_group(&a, "g", 40, 25) && says("with its groups"));
    kacceso_liberar(&a);
    check("joining a group that does not fit", put(&a, "x", 0, 40) && put_group(&a, "g", 40, 25) &&
          !join(&a, "x", g, 1) && says("with its groups"));
    kacceso_liberar(&a);
    check("a list that does not fit with its groups", put(&a, "x", 0, 1) && put_group(&a, "g", 100, 60) &&
          join(&a, "x", g, 1) && !put(&a, "x", 0, 5) && says("with its groups"));
    kacceso_liberar(&a);
    check("40 + 40 with 16 in common fit", put(&a, "x", 0, 40) && put_group(&a, "g", 24, 40) && join(&a, "x", g, 1) &&
          total(&a, "x") == 64);
    kacceso_liberar(&a);

    char names[KACCESO_GRUPOS_MAX + 1][16];
    const char* list[KACCESO_GRUPOS_MAX + 1];
    bool ok = put(&a, "x", 0, 0);
    for (size_t i = 0; i <= KACCESO_GRUPOS_MAX; i++) {
        snprintf(names[i], sizeof names[i], "g%zu", i);
        list[i] = names[i];
        if (i < KACCESO_GRUPOS_MAX) ok = ok && put_group(&a, names[i], i, 1);
    }
    check("64 groups", ok);
    check("16 groups for one", join(&a, "x", list, KACCESO_GRUPOS_DE_UNO) && total(&a, "x") == 16);
    check("all that can be is read again", round_trip(&a));
    check("not 17", !join(&a, "x", list, KACCESO_GRUPOS_DE_UNO + 1) && says("too many groups"));
    check("not 65 groups", !put_group(&a, names[KACCESO_GRUPOS_MAX], 0, 1) && says("too many groups"));
    check("but one of them can change", put_group(&a, names[0], 5, 2));
    kacceso_liberar(&a);

    ok = true;
    for (size_t i = 0; i < KACCESO_PERSONAS_MAX; i++) {
        char name[16];
        snprintf(name, sizeof name, "p%zu", i);
        ok = ok && put(&a, name, 0, 1);
    }
    check("256 computers", ok && a.n_personas == KACCESO_PERSONAS_MAX && round_trip(&a));
    check("not 257", !put(&a, "other", 0, 1) && says("too many computers"));
    check("one goes and another comes", kacceso_quitar(&a, "p0") && put(&a, "other", 0, 1));
    kacceso_liberar(&a);

    for (int i = 1; i <= KACCESO_CAMBIOS_MAX + 5; i++) {
        char who[16];
        snprintf(who, sizeof who, "p%d", i);
        kacceso_anotar(&a, "now", "ana", "access.add", who);
    }
    check("the last 32 changes", a.n_cambios == KACCESO_CAMBIOS_MAX && a.serie == KACCESO_CAMBIOS_MAX + 5 &&
          a.cambios[0].serie == 6 && !strcmp(a.cambios[0].objetivo, "p6") &&
          a.cambios[KACCESO_CAMBIOS_MAX - 1].serie == a.serie && round_trip(&a));
    kacceso_liberar(&a);
}

#define HEAD "{\"version\":1,\"serial\":3,"
#define PERSON(x) HEAD "\"groups\":{\"g\":[]},\"changes\":[],\"people\":{\"a\":{\"enabled\":true,\"groups\":[],\"permissions\":[]},\"b\":" x "}}"
#define STATE(p) "[{\"permission\":\"" p "\",\"scope\":\"x\"}]"

static void broken(void) {
    KAcceso a;
    static const char GOOD[] = PERSON("{\"enabled\":false,\"groups\":[\"g\"],\"permissions\":" STATE("state.read") "}");
    check("the good one", read_text(GOOD, &a) && !kacceso_persona(&a, "b")->activa && a.serie == 3);
    kacceso_liberar(&a);
    // Cortado por cualquier sitio: nunca vale ni deja nada (LSan mira las fugas).
    for (size_t n = 0; n < sizeof GOOD - 1; n++) {
        KAcceso cut;
        if (!kacceso_leer(GOOD, n, &cut, err, sizeof err) && !cut.personas && !cut.grupos && !cut.n_personas) continue;
        printf("FAIL cut at %zu\n", n);
        fails++;
        kacceso_liberar(&cut);
    }
    static const char* const BAD[] = {
        "[]", "null", "1", "{}",
        "{\"version\":2,\"serial\":3,\"groups\":{},\"people\":{},\"changes\":[]}",
        "{\"version\":1,\"groups\":{},\"people\":{},\"changes\":[]}",
        "{\"version\":1,\"serial\":-1,\"groups\":{},\"people\":{},\"changes\":[]}",
        "{\"version\":1,\"serial\":\"3\",\"groups\":{},\"people\":{},\"changes\":[]}",
        HEAD "\"groups\":[],\"people\":{},\"changes\":[]}",
        HEAD "\"groups\":{},\"people\":[],\"changes\":[]}",
        HEAD "\"groups\":{},\"people\":{}}",
        HEAD "\"groups\":{},\"people\":{},\"changes\":[1]}",
        HEAD "\"groups\":{},\"people\":{},\"changes\":[{\"time\":\"x\"}]}",
        HEAD "\"groups\":{\"g\":{}},\"people\":{},\"changes\":[]}",
        HEAD "\"groups\":{\"A B\":[]},\"people\":{},\"changes\":[]}",
        HEAD "\"groups\":{\"g\":" STATE("memory.read") "},\"people\":{},\"changes\":[]}",
        PERSON("1"), PERSON("{}"),
        PERSON("{\"groups\":[],\"permissions\":[]}"),
        PERSON("{\"enabled\":1,\"groups\":[],\"permissions\":[]}"),
        PERSON("{\"enabled\":true,\"permissions\":[]}"),
        PERSON("{\"enabled\":true,\"groups\":[]}"),
        PERSON("{\"enabled\":true,\"groups\":[\"ghost\"],\"permissions\":[]}"),
        PERSON("{\"enabled\":true,\"groups\":[7],\"permissions\":[]}"),
        PERSON("{\"enabled\":true,\"groups\":[],\"permissions\":" STATE("memory.write") "}"),
        PERSON("{\"enabled\":true,\"groups\":[],\"permissions\":" STATE("fly") "}"),
        PERSON("{\"enabled\":true,\"groups\":[],\"permissions\":[{\"permission\":7}]}"),
    };
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        if (!read_text(BAD[i], &a) && err[0] && !a.personas && !a.grupos) continue;
        printf("FAIL accepted, or without a message: %s\n", BAD[i]);
        fails++;
        kacceso_liberar(&a);
    }
    check("a file that is not there is empty", kacceso_abrir("/nonexistent/access.json", &a, err, sizeof err) && !a.n_personas);
    check("one that cannot be read is not", !kacceso_abrir("/", &a, err, sizeof err));
}

static bool shared_as(const KAcceso* a, const char* path, const char* folder) {
    const KCompartida* s = kacceso_carpeta(a, path);
    return folder ? s && strcmp(s->carpeta, folder) == 0 : !s;
}

static void shares(void) {
    KAcceso a = { 0 };
    check("share two, one inside the other", kacceso_compartir(&a, "/srv/docs", false, false, err, sizeof err) &&
          kacceso_compartir(&a, "/srv/docs/team", true, true, err, sizeof err) && round_trip(&a));
    check("the deepest one", shared_as(&a, "/srv/docs/team/x", "/srv/docs/team") && shared_as(&a, "/srv/docs/x", "/srv/docs") &&
          shared_as(&a, "/srv/docs", "/srv/docs"));
    check("not one that only starts the same", shared_as(&a, "/srv/docs2", NULL) && shared_as(&a, "/srv", NULL) &&
          shared_as(&a, "/srv/docs/team2", "/srv/docs"));
    check("sharing again changes how", kacceso_compartir(&a, "/srv/docs", true, false, err, sizeof err) && a.n_carpetas == 2 &&
          kacceso_carpeta(&a, "/srv/docs")->escribir);
    static const char* const BAD[] = { "", "srv", "/srv/", "/srv//x", "/srv/../etc", "/srv/./x", "*" };
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        if (!kacceso_compartir(&a, BAD[i], false, false, err, sizeof err)) continue;
        printf("FAIL shared \"%s\"\n", BAD[i]);
        fails++;
    }
    check("stop sharing", kacceso_no_compartir(&a, "/srv/docs/team") && !kacceso_no_compartir(&a, "/srv/docs/team") &&
          shared_as(&a, "/srv/docs/team/x", "/srv/docs"));
    kacceso_liberar(&a);

    memset(&a, 0, sizeof a);
    char folder[32];
    bool ok = true;
    for (int i = 0; i < KACCESO_CARPETAS_MAX; i++) {
        snprintf(folder, sizeof folder, "/srv/f%d", i);
        ok = ok && kacceso_compartir(&a, folder, false, false, err, sizeof err);
    }
    check("as many folders as fit", ok && round_trip(&a) && !kacceso_compartir(&a, "/srv/more", false, false, err, sizeof err));
    kacceso_liberar(&a);

    KPermiso p = { 0 };
    static const struct { const char* scope; bool ok; } SCOPES[] = {
        { "*", true }, { "/srv/docs", true }, { "/", false }, { "docs", false }, { "/srv/docs/", false },
        { "/srv/docs/*", false }, { "/srv/../etc", false }, { "", false },
    };
    for (size_t i = 0; i < sizeof SCOPES / sizeof *SCOPES; i++) {
        snprintf(p.permiso, sizeof p.permiso, "shares.read");
        snprintf(p.alcance, sizeof p.alcance, "%s", SCOPES[i].scope);
        memset(&a, 0, sizeof a);
        bool put_it = kacceso_poner(&a, "laptop", &p, 1, err, sizeof err);
        char* json = put_it ? kacceso_json(&a) : NULL;
        KAcceso b = { 0 };
        bool read = json && read_text(json, &b);
        if ((put_it && read) != SCOPES[i].ok) {
            printf("FAIL shares.read \"%s\"\n", SCOPES[i].scope);
            fails++;
        }
        if (read) kacceso_liberar(&b);
        free(json);
        kacceso_liberar(&a);
    }
}

// Las cuentas de Linux apagadas y el interruptor de añadir usuarios desde otro equipo.
static void users(void) {
    KAcceso a, b;
    memset(&a, 0, sizeof a);
    a.admin_remoto = a.usuarios_remotos = true;
    check("lock some", kacceso_apagar_cuenta(&a, "ana", true, err, sizeof err) && kacceso_apagar_cuenta(&a, "bob", true, err, sizeof err) &&
                       kacceso_apagar_cuenta(&a, "ana", true, err, sizeof err) && a.n_apagadas == 2);
    char* json = kacceso_json(&a);
    bool read = json && kacceso_leer(json, strlen(json), &b, err, sizeof err);
    check("they are kept", read && b.usuarios_remotos && kacceso_cuenta_apagada(&b, "ana") && kacceso_cuenta_apagada(&b, "bob") && !kacceso_cuenta_apagada(&b, "eve"));
    if (read) kacceso_liberar(&b);
    free(json);
    check("unlock", kacceso_apagar_cuenta(&a, "ana", false, err, sizeof err) && !kacceso_cuenta_apagada(&a, "ana") && kacceso_cuenta_apagada(&a, "bob"));
    kacceso_liberar(&a);
    static const char* const BAD[] = { "\"remote_users\":1", "\"users_off\":{}", "\"users_off\":[1]", "\"users_off\":[\"\"]",
                                       "\"users_off\":[\"a23456789012345678901234567890123\"]" };
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        char text[256];
        snprintf(text, sizeof text, "{\"version\":1,\"serial\":1,\"groups\":{},\"people\":{},\"changes\":[],%s}", BAD[i]);
        check(BAD[i], !kacceso_leer(text, strlen(text), &b, err, sizeof err));
    }
}

int main(void) {
    dc_init();
    lists();
    shares();
    users();
    refused();
    limits();
    broken();
    if (fails == 0) printf("OK\n");
    return fails ? 1 : 0;
}
