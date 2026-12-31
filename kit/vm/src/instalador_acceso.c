// Quién entra por la pasarela y qué puede (access.json, demonio/acceso.h): las
// órdenes access-* de kintsugi-installer. Corre con root.
//
//   access-permissions SERIE NOMBRE [PERMISO ALCANCE]...   su lista entera
//   access-groups SERIE NOMBRE [GRUPO]...                  sus grupos, todos
//   access-enable|access-disable SERIE NOMBRE
//   access-group SERIE GRUPO [PERMISO ALCANCE]...          crea el grupo o cambia su lista
//   access-group-remove SERIE GRUPO
//   access-admin SERIE on|off                              si un administrador puede cambiar cosas desde otro equipo
//   access-users SERIE on|off                              si además puede añadir equipos y cuentas de Linux
//   access-screen SERIE on|off                             si los módulos pueden poner apps en la pantalla
//   access-name SERIE on NOMBRE|off                        cómo se llama este equipo para los demás; off: como su host
//   access-terminal SERIE on USUARIO|off                   si se abren terminales desde otro equipo, y con qué cuenta
//
// SERIE es la del access.json que vio quien lo pide (0 si no había): si otro lo
// cambió mientras, no se hace, para no devolver un permiso recién quitado.
#define _GNU_SOURCE
#include "instalador.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define fallo kinstalador_fallo

// Los tokens de antes de que existiera access.json: sus permisos firmados pasan a
// ser su lista. Uno que no se entiende tampoco lo acepta el demonio.
static bool convertir(const KRutas* r, KAcceso* a, char* err, size_t err_size) {
    DIR* d = opendir(r->remoto);
    bool ok = true;
    for (struct dirent* e; ok && d && (e = readdir(d));) {
        size_t largo = strlen(e->d_name);
        if (largo < 6 || strcmp(e->d_name + largo - 5, ".json") != 0) continue;
        char ruta[PATH_MAX + 300];
        snprintf(ruta, sizeof ruta, "%s/%s", r->remoto, e->d_name);
        size_t len = 0;
        char* texto = kleer_archivo(ruta, KTOKEN_REMOTO_TEXTO_MAX, &len, NULL, 0);
        KTokenRemoto t;
        if (texto && ktoken_remoto_cuerpo_leer(texto, len, &t, NULL, 0) && !kacceso_persona(a, t.nombre))
            ok = kacceso_poner(a, t.nombre, t.permisos, t.n_permisos, err, err_size);
        free(texto);
    }
    if (d) closedir(d);
    return ok;
}

bool kinstalador_acceso_abrir(const KRutas* r, KAcceso* a) {
    char candado[PATH_MAX + 8], err[320] = "";
    snprintf(candado, sizeof candado, "%s.lock", r->acceso);
    if (mkdir(r->datos, 0755) != 0 && errno != EEXIST) {
        fallo("%s: %s", r->datos, strerror(errno));
        return false;
    }
    // Hasta que acaba el proceso.
    int fd = open(candado, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0 || flock(fd, LOCK_EX) != 0) {
        fallo("%s: %s", candado, strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }
    if (!kacceso_abrir(r->acceso, a, err, sizeof err)) {
        fallo("%s: %s", r->acceso, err);
        return false;
    }
    if (convertir(r, a, err, sizeof err)) return true;
    kacceso_liberar(a);
    fallo("%s", err);
    return false;
}

bool kinstalador_acceso_guardar(const KRutas* r, KAcceso* a, const char* accion, const char* objetivo) {
    char hora[32], por[64], err[320] = "out of memory";
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(hora, sizeof hora, "%Y-%m-%dT%H:%M:%S%z", &tm);   // como en audit.log
    kinstalador_quien(por, sizeof por);
    // Con el candado puesto: tiene que poder ahora, y seguir pudiendo después de su propio cambio.
    if (strncmp(por, "remote.", 7) == 0 && !kinstalador_puede_administrar(a, por + 7)) {
        fallo("a computer cannot take away its own access: do it on that computer");
        return false;
    }
    kacceso_anotar(a, hora, por, accion, objetivo);
    char* json = kacceso_json(a);
    bool ok = json && kescribir_atomico(r->acceso, json, strlen(json), 0644, err, sizeof err);
    free(json);
    if (!ok) fallo("%s", err);
    return ok;
}

int kinstalador_acceso(const KRutas* r, const char* orden, int argc, char** argv) {
    static const struct {
        const char *orden, *accion;
    } ORDENES[] = {
        { "access-permissions", "access.permissions" }, { "access-groups", "access.groups" },
        { "access-enable", "access.enable" },           { "access-disable", "access.disable" },
        { "access-group", "group.permissions" },        { "access-group-remove", "group.remove" },
        { "access-admin", "access.admin" },             { "access-users", "access.users" },
                   { "access-screen", "access.screen" },
        { "access-terminal", "access.terminal" },       { "access-name", "access.name" },
    };
    const char* accion = NULL;
    for (size_t i = 0; i < sizeof ORDENES / sizeof *ORDENES; i++)
        if (strcmp(orden, ORDENES[i].orden) == 0) accion = ORDENES[i].accion;
    if (!accion) return fallo("unknown command: %s", orden);
    char* fin = NULL;
    long long serie = argc >= 2 ? strtoll(argv[0], &fin, 10) : 0;
    if (argc < 2 || fin == argv[0] || *fin) return fallo("usage: %s SERIAL NAME ...", orden);
    const char* nombre = argv[1];
    argc -= 2;
    argv += 2;
    bool con_lista = !strcmp(orden, "access-permissions") || !strcmp(orden, "access-group");
    bool con_cuenta = (!strcmp(orden, "access-terminal") || !strcmp(orden, "access-name")) && argc == 1;
    if (argc && !con_lista && !con_cuenta && strcmp(orden, "access-groups") != 0) return fallo("%s: too many arguments", orden);
    KPermiso p[KPERMISOS_MAX];
    size_t n = 0;
    if (con_lista && !kinstalador_permisos(argc, argv, true, p, &n)) return 1;

    KAcceso a;
    if (!kinstalador_acceso_abrir(r, &a)) return 1;
    char err[320] = "";
    bool ok = a.serie == serie;
    if (!ok) snprintf(err, sizeof err, "the access list changed meanwhile: look at it again");
    else if (!strcmp(orden, "access-admin")) {
        ok = !strcmp(nombre, "on") || !strcmp(nombre, "off");
        a.admin_remoto = !strcmp(nombre, "on");
        if (!a.admin_remoto) a.usuarios_remotos = false;   // al volver a encenderlo, se decide otra vez
        if (!ok) snprintf(err, sizeof err, "usage: access-admin SERIAL on|off");
    } else if (!strcmp(orden, "access-users")) {
        ok = !strcmp(nombre, "on") || !strcmp(nombre, "off");
        a.usuarios_remotos = !strcmp(nombre, "on");
        if (!ok) snprintf(err, sizeof err, "usage: access-users SERIAL on|off");
        else if (a.usuarios_remotos && !a.admin_remoto) {
            ok = false;
            snprintf(err, sizeof err, "changes from other computers are off: turn them on first (kintsugictl access admin on)");
        }
    } else if (!strcmp(orden, "access-screen")) {
        ok = !strcmp(nombre, "on") || !strcmp(nombre, "off");
        a.pantalla = !strcmp(nombre, "on");
        if (!ok) snprintf(err, sizeof err, "usage: access-screen SERIAL on|off");
    } else if (!strcmp(orden, "access-terminal")) {
        ok = (!strcmp(nombre, "on") && argc == 1) || (!strcmp(nombre, "off") && argc == 0);
        if (!ok) snprintf(err, sizeof err, "usage: access-terminal SERIAL on USER|off");
        ok = ok && (argc == 0 || kinstalador_cuenta(argv[0], err, sizeof err));
        snprintf(a.terminal, sizeof a.terminal, "%s", ok && argc ? argv[0] : "");
    } else if (!strcmp(orden, "access-name")) {
        ok = (!strcmp(nombre, "on") && argc == 1 && kacceso_equipo_vale(argv[0])) || (!strcmp(nombre, "off") && argc == 0);
        if (!ok) snprintf(err, sizeof err, "usage: access-name SERIAL on NAME|off (lowercase letters, digits, '-' and '_', up to %d)",
                          KACCESO_EQUIPO_MAX - 1);
        snprintf(a.equipo, sizeof a.equipo, "%s", ok && argc ? argv[0] : "");
    } else if (!strcmp(orden, "access-group")) ok = kacceso_poner_grupo(&a, nombre, p, n, err, sizeof err);
    else if (!strcmp(orden, "access-group-remove")) ok = kacceso_quitar_grupo(&a, nombre, err, sizeof err);
    else if (!strcmp(orden, "access-groups"))
        ok = kacceso_poner_grupos(&a, nombre, (const char* const*)argv, (size_t)argc, err, sizeof err);
    else if (con_lista && !kacceso_persona(&a, nombre)) {
        // Se entra emparejando (remote-add): aquí no se crea a nadie.
        ok = false;
        snprintf(err, sizeof err, "there is no computer called \"%.80s\"", nombre);
    } else if (con_lista) ok = kacceso_poner(&a, nombre, p, n, err, sizeof err);
    else ok = kacceso_encender(&a, nombre, !strcmp(orden, "access-enable"), err, sizeof err);
    if (!ok) fallo("%s", err);
    ok = ok && kinstalador_acceso_guardar(r, &a, accion, nombre);
    kacceso_liberar(&a);
    if (ok) printf("%s %s\n", accion, nombre);
    return ok ? 0 : 1;
}
