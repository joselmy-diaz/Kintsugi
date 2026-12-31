// Las carpetas compartidas (access.json, `shares`): access-share y access-unshare de
// kintsugi-installer. Corre con root.
//
//   access-share SERIE CARPETA read|write visible|hidden
//   access-unshare SERIE CARPETA
//
// El usuario del demonio llega a ellas con una ACL: no cambia el dueño ni el modo de nada. La pone
// setfacl con el usuario dueño de la carpeta, no con root: recorre rutas, y su dueño podría cambiar
// un archivo por un enlace a otro sitio a mitad. Así solo puede dar lo que ya es suyo.
#define _GNU_SOURCE
#include "instalador.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/openat2.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define fallo kinstalador_fallo

typedef struct { uid_t uid; gid_t gid; } Usuario;

static bool el_demonio(const KRutas* r, Usuario* u) {
    if (r->prueba) {
        const char* otro = getenv("KINTSUGI_TEST_USER");
        u->uid = otro ? (uid_t)atoi(otro) : geteuid();
        u->gid = otro ? (gid_t)atoi(otro) : getegid();
        return true;
    }
    const struct passwd* pw = getpwnam("kintsugi");
    if (!pw) {
        fallo("user kintsugi does not exist");
        return false;
    }
    *u = (Usuario){ pw->pw_uid, pw->pw_gid };
    return true;
}

// Con ese usuario y sin ningún grupo más.
static bool ser(Usuario u) {
    if (geteuid() != 0) return geteuid() == u.uid;
    return setgroups(0, NULL) == 0 && setgid(u.gid) == 0 && setuid(u.uid) == 0 && (u.uid == 0 || setuid(0) != 0);
}

static int esperar(pid_t hijo) {
    int estado = 0;
    while (hijo > 0 && waitpid(hijo, &estado, 0) < 0)
        if (errno != EINTR) return -1;
    return hijo > 0 && WIFEXITED(estado) ? WEXITSTATUS(estado) : -1;
}

/** ¿Llega el demonio a la carpeta? Se prueba siendo él. */
static bool llega(Usuario demonio, const char* carpeta, bool escribir) {
    pid_t hijo = fork();
    if (hijo == 0) _exit(ser(demonio) && access(carpeta, R_OK | X_OK | (escribir ? W_OK : 0)) == 0 ? 0 : 1);
    return esperar(hijo) == 0;
}

// setfacl -P: no sigue enlaces. Lo de dentro que no es del dueño se queda como está, así que el
// código de salida no dice nada: se mira después si el demonio llega.
static bool setfacl(Usuario dueno, bool todo, const char* accion, const char* reglas, const char* carpeta) {
    static const char* const DONDE[] = { "/usr/bin/setfacl", "/bin/setfacl", "/usr/sbin/setfacl" };
    const char* programa = NULL;
    for (size_t i = 0; i < 3 && !programa; i++)
        if (access(DONDE[i], X_OK) == 0) programa = DONDE[i];
    if (!programa) {
        fallo("setfacl is missing (package acl)");
        return false;
    }
    fflush(NULL);
    pid_t hijo = fork();
    if (hijo == 0) {
        int nada = open("/dev/null", O_RDWR);
        if (!ser(dueno) || nada < 0 || dup2(nada, 0) < 0 || dup2(nada, 1) < 0 || dup2(nada, 2) < 0) _exit(126);
        char* const argv[] = { "setfacl", todo ? "-RP" : "-P", (char*)accion, (char*)reglas, "--", (char*)carpeta, NULL };
        char* const entorno[] = { "PATH=/usr/bin:/bin", "LC_ALL=C", NULL };
        execve(programa, argv, entorno);
        _exit(127);
    }
    int codigo = esperar(hijo);
    if (codigo >= 0 && codigo < 126) return true;
    fallo("setfacl could not run");
    return false;
}

static bool prohibida(const KRutas* r, const char* carpeta) {
    // Ni ellas, ni lo de dentro, ni una que las contenga.
    const char* const NO[] = { "/etc", "/root", "/proc", "/sys", "/dev", "/boot", "/run", "/usr", "/var/log", "/var/lib/kintsugi",
                               r->datos, r->run, r->log_dir };
    for (size_t i = 0; i < sizeof NO / sizeof *NO; i++)
        if (NO[i][0] && (kcarpeta_dentro(NO[i], carpeta) || kcarpeta_dentro(carpeta, NO[i]))) return true;
    return false;
}

// Los datos de la carpeta, si es una de verdad y ninguna parte de la ruta es un enlace.
static bool mirar(const char* carpeta, struct stat* st) {
    struct open_how como = { .flags = O_PATH | O_DIRECTORY | O_CLOEXEC, .resolve = RESOLVE_NO_SYMLINKS };
    int fd = (int)syscall(SYS_openat2, AT_FDCWD, carpeta, &como, sizeof como);
    bool ok = fd >= 0 && fstat(fd, st) == 0;
    if (!ok) fallo("%s: %s", carpeta, errno == ELOOP ? "it goes through a link: give the real folder" : strerror(errno));
    if (fd >= 0) close(fd);
    return ok;
}

// Las de encima que son suyas y no dejan pasar a todos: solo atravesarlas, sin ver lo que hay.
static bool dejar_pasar(Usuario dueno, Usuario demonio, const char* carpeta) {
    char una[KALCANCE_MAX], reglas[64];
    snprintf(una, sizeof una, "%s", carpeta);
    snprintf(reglas, sizeof reglas, "u:%u:x", (unsigned)demonio.uid);
    for (char* barra; (barra = strrchr(una, '/')) && barra != una;) {
        *barra = '\0';
        struct stat st;
        if (stat(una, &st) != 0 || st.st_uid != dueno.uid || (st.st_mode & S_IXOTH)) continue;
        if (!setfacl(dueno, false, "-m", reglas, una)) return false;
    }
    return true;
}

static bool dar(const char* carpeta, const struct stat* st, Usuario demonio, bool escribir) {
    if (st->st_uid == demonio.uid) return true;
    // Aunque ya llegue a la carpeta, puede no llegar a lo de dentro: la ACL se pone igual.
    if (st->st_uid == 0 && geteuid() == 0 && demonio.uid != 0) {
        if (llega(demonio, carpeta, escribir)) return true;
        fallo("%s belongs to root: give the user kintsugi access to it first (setfacl)", carpeta);
        return false;
    }
    Usuario dueno = { st->st_uid, st->st_gid };
    char reglas[160];
    unsigned d = (unsigned)demonio.uid;
    // Lo que cree el demonio también lo puede cambiar el dueño de la carpeta.
    snprintf(reglas, sizeof reglas, "u:%u:%s,d:u:%u:%s,d:u:%u:rwX", d, escribir ? "rwX" : "rX", d, escribir ? "rwX" : "rX",
             (unsigned)dueno.uid);
    if (!dejar_pasar(dueno, demonio, carpeta) || !setfacl(dueno, true, "-m", reglas, carpeta)) return false;
    if (llega(demonio, carpeta, escribir)) return true;
    fallo("%s: the user kintsugi still cannot enter it: look at the folders above it", carpeta);
    return false;
}

static void quitar(const char* carpeta, const struct stat* st, Usuario demonio) {
    if (st->st_uid == demonio.uid || (st->st_uid == 0 && demonio.uid != 0)) return;
    char reglas[64];
    snprintf(reglas, sizeof reglas, "u:%u,d:u:%u", (unsigned)demonio.uid, (unsigned)demonio.uid);
    setfacl((Usuario){ st->st_uid, st->st_gid }, true, "-x", reglas, carpeta);
}

int kinstalador_carpetas(const KRutas* r, const char* orden, int argc, char** argv) {
    bool compartir = strcmp(orden, "access-share") == 0;
    char* fin = NULL;
    long long serie = argc ? strtoll(argv[0], &fin, 10) : 0;
    if (argc != (compartir ? 4 : 2) || fin == argv[0] || *fin)
        return fallo("usage: access-share SERIAL FOLDER read|write visible|hidden, access-unshare SERIAL FOLDER");
    const char* carpeta = argv[1];
    bool escribir = compartir && strcmp(argv[2], "write") == 0, ocultos = compartir && strcmp(argv[3], "hidden") == 0;
    if (compartir && ((!escribir && strcmp(argv[2], "read") != 0) || (!ocultos && strcmp(argv[3], "visible") != 0)))
        return fallo("access-share: read or write, and visible or hidden");
    if (!kcarpeta_valida(carpeta)) return fallo("not a folder that can be shared: \"%.200s\"", carpeta);
    if (compartir && prohibida(r, carpeta)) return fallo("%s belongs to the system: it cannot be shared", carpeta);
    Usuario demonio;
    struct stat st;
    if (!el_demonio(r, &demonio)) return 1;
    bool esta = compartir || access(carpeta, F_OK) == 0;   // una borrada se puede dejar de compartir
    if (esta && !mirar(carpeta, &st)) return 1;

    KAcceso a;
    if (!kinstalador_acceso_abrir(r, &a)) return 1;
    char err[320] = "";
    bool ok = a.serie == serie;
    if (!ok) snprintf(err, sizeof err, "the access list changed meanwhile: look at it again");
    else if (compartir) ok = kacceso_compartir(&a, carpeta, escribir, ocultos, err, sizeof err);
    else if (!(ok = kacceso_no_compartir(&a, carpeta))) snprintf(err, sizeof err, "%s is not shared", carpeta);
    if (!ok) fallo("%s", err);
    // Compartir: primero que llegue. Dejar de compartir: primero que deje de estar.
    ok = ok && (!compartir || dar(carpeta, &st, demonio, escribir)) &&
         kinstalador_acceso_guardar(r, &a, compartir ? "share.add" : "share.remove", carpeta);
    // Si otra compartida la contiene o está dentro, la ACL sigue haciendo falta.
    bool otra = false;
    for (size_t i = 0; i < a.n_carpetas; i++)
        otra |= kcarpeta_dentro(a.carpetas[i].carpeta, carpeta) || kcarpeta_dentro(carpeta, a.carpetas[i].carpeta);
    if (ok && !compartir && esta && !otra) quitar(carpeta, &st, demonio);
    kacceso_liberar(&a);
    if (ok) printf("%s %s\n", compartir ? "share.add" : "share.remove", carpeta);
    return ok ? 0 : 1;
}
