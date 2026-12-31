// Las cuentas de Linux de este equipo: las órdenes access-user-* de kintsugi-installer. Corre con root y las
// cambia con las herramientas del sistema (useradd, usermod, userdel y chpasswd), nunca a mano.
//
//   access-user-add SERIE NOMBRE [NOMBRE COMPLETO]   < contraseña, en una línea
//   access-user-password SERIE NOMBRE                < contraseña
//   access-user-lock|access-user-unlock SERIE NOMBRE
//   access-user-admin SERIE NOMBRE on|off            si es administrador (wheel o sudo): solo en el propio equipo
//   access-user-remove SERIE NOMBRE                  su carpeta se queda, cerrada
//
// Usan la SERIE, el candado y los `changes` de access.json, como las demás access-*: así se sabe quién hizo qué.
//
// Desde otro equipo (instalador_remoto.c) solo se tocan cuentas corrientes: ninguna que pueda ser root. Si no,
// una clave de administrador robada se haría con el equipo cambiando una contraseña.
#define _GNU_SOURCE
#include "instalador.h"
#include "demonio/cuentas.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define fallo kinstalador_fallo
#define CLAVE_MIN 8
#define CLAVE_MAX 200
#define SUDOERS_MAX (1024u * 1024)

static const char* g_clave;
void kinstalador_clave(const char* clave) { g_clave = clave; }

// ============================================================================
// Las herramientas
// ============================================================================

// Ejecuta ARGV0 y espera. `entrada`: lo que se le escribe, o NULL. false, tras decir su última línea.
static bool lanzar(const KRutas* r, const char* entrada, const char* const args[]) {
    static const char* const CARPETAS[] = { "/usr/sbin", "/usr/bin", "/sbin", "/bin" };
    char programa[64] = "", base[PATH_MAX];
    for (size_t i = 0; i < sizeof CARPETAS / sizeof *CARPETAS && !programa[0]; i++) {
        snprintf(programa, sizeof programa, "%s/%s", CARPETAS[i], args[0]);
        if (access(programa, X_OK) != 0) programa[0] = '\0';
    }
    if (!programa[0]) {
        fallo("%s is not in /usr/sbin or /usr/bin", args[0]);
        return false;
    }
    const char* argv[20] = { args[0] };
    size_t n = 1;
    kcuentas_sistema(r, base);
    if (r->prueba) argv[n++] = "--prefix", argv[n++] = base;
    for (size_t i = 1; args[i] && n < 19; i++) argv[n++] = args[i];
    int dentro[2], fuera[2];
    if (pipe2(dentro, O_CLOEXEC) != 0) return fallo("%s", strerror(errno)), false;
    if (pipe2(fuera, O_CLOEXEC) != 0) {
        close(dentro[0]);
        close(dentro[1]);
        return fallo("%s", strerror(errno)), false;
    }
    fflush(NULL);
    pid_t hijo = fork();
    if (hijo == 0) {
        dup2(dentro[0], STDIN_FILENO);
        dup2(fuera[1], STDOUT_FILENO);
        dup2(fuera[1], STDERR_FILENO);
        signal(SIGPIPE, SIG_DFL);
        char* const entorno[] = { "PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C", NULL };
        execve(programa, (char* const*)argv, entorno);
        _exit(127);
    }
    close(dentro[0]);
    close(fuera[1]);
    void (*antes)(int) = signal(SIGPIPE, SIG_IGN);
    bool escrito = !entrada || write(dentro[1], entrada, strlen(entrada)) == (ssize_t)strlen(entrada);
    close(dentro[1]);
    signal(SIGPIPE, antes);
    // Se queda con lo último: los avisos van delante.
    char texto[1024], *linea = texto;
    size_t hay = 0;
    for (ssize_t m; hijo > 0;) {
        if (hay == sizeof texto - 1) memmove(texto, texto + 512, hay -= 512);
        m = read(fuera[0], texto + hay, sizeof texto - 1 - hay);
        if (m < 0 && errno == EINTR) continue;
        if (m <= 0) break;
        hay += (size_t)m;
    }
    close(fuera[0]);
    while (hay && isspace((unsigned char)texto[hay - 1])) hay--;
    texto[hay] = '\0';
    if (strrchr(texto, '\n')) linea = strrchr(texto, '\n') + 1;
    int estado = 0;
    while (hijo > 0 && waitpid(hijo, &estado, 0) < 0 && errno == EINTR) {}
    if (hijo > 0 && escrito && WIFEXITED(estado) && WEXITSTATUS(estado) == 0) return true;
    fallo("%s", *linea ? linea : "the system could not do it");
    return false;
}
#define EJECUTAR(...) lanzar(r, NULL, (const char* const[]){ __VA_ARGS__, NULL })

static bool poner_clave(const KRutas* r, const char* nombre, const char* clave) {
    char linea[KACCESO_CUENTA_MAX + CLAVE_MAX + 4];
    snprintf(linea, sizeof linea, "%s:%s\n", nombre, clave);
    bool ok = lanzar(r, linea, (const char* const[]){ "chpasswd", NULL });
    explicit_bzero(linea, sizeof linea);
    return ok;
}

// ============================================================================
// Qué cuenta
// ============================================================================

static bool buscar(const KRutas* r, const KAcceso* a, const char* nombre, KCuenta* out) {
    KCuenta* todas = calloc(KCUENTAS_MAX, sizeof *todas);
    size_t n = todas ? kcuentas_leer(r, a, todas, KCUENTAS_MAX) : 0;
    bool esta = false;
    for (size_t i = 0; i < n && !esta; i++)
        if ((esta = !strcmp(todas[i].nombre, nombre))) *out = todas[i];
    free(todas);
    return esta;
}

// ¿Sale el nombre, como palabra, en ese archivo? Si está y no se puede leer, cuenta como que sí.
static bool nombrada(const char* ruta, const char* nombre) {
    struct stat st;
    if (stat(ruta, &st) != 0) return errno != ENOENT && errno != ENOTDIR;
    char* texto = kleer_archivo(ruta, SUDOERS_MAX, NULL, NULL, 0);
    bool esta = texto == NULL;
    size_t largo = strlen(nombre);
    for (const char* p = texto; p && !esta && (p = strstr(p, nombre)); p++) {
        char antes = p == texto ? ' ' : p[-1], tras = p[largo];
        esta = !(isalnum((unsigned char)antes) || strchr("_-", antes)) && !(isalnum((unsigned char)tras) || (tras && strchr("_-", tras)));
    }
    free(texto);
    return esta;
}

// ¿Puede ser root sin estar en wheel, porque sudo o doas la nombran?
static bool en_sudoers(const KRutas* r, const char* nombre) {
    char base[PATH_MAX], ruta[PATH_MAX + 320];
    kcuentas_sistema(r, base);
    static const char* const ARCHIVOS[] = { "sudoers", "doas.conf" };
    for (size_t i = 0; i < sizeof ARCHIVOS / sizeof *ARCHIVOS; i++) {
        snprintf(ruta, sizeof ruta, "%s/etc/%s", base, ARCHIVOS[i]);
        if (nombrada(ruta, nombre)) return true;
    }
    snprintf(ruta, sizeof ruta, "%s/etc/sudoers.d", base);
    DIR* d = opendir(ruta);
    if (!d) return errno != ENOENT;
    bool esta = false;
    for (struct dirent* e; !esta && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(ruta, sizeof ruta, "%s/etc/sudoers.d/%s", base, e->d_name);
        esta = nombrada(ruta, nombre);
    }
    closedir(d);
    return esta;
}

// ============================================================================
// Cada orden
// ============================================================================

static bool texto_vale(const char* s, const char* sin, size_t min, size_t max) {
    size_t n = strlen(s);
    for (const char* p = s; *p; p++)
        if ((unsigned char)*p < ' ' || *p == 127 || strchr(sin, *p)) return false;
    return n >= min && n <= max;
}

static bool crear(const KRutas* r, const char* nombre, const char* completo, const char* clave) {
    char base[PATH_MAX], casa[PATH_MAX + 64];
    struct stat st;
    kcuentas_sistema(r, base);
    snprintf(casa, sizeof casa, "%s/home/%s", base, nombre);
    // Los nombres de los servicios de Kintsugi: el demonio y la pasarela se fían de su cuenta.
    if (!strncmp(nombre, "kintsugi", strlen("kintsugi"))) return fallo("\"%s\" is a reserved name: choose another", nombre), false;
    if (!texto_vale(completo, ":,", 0, KCUENTA_COMPLETO_MAX - 1)) return fallo("the full name has characters that are not valid, or is too long"), false;
    // La de alguien que se quitó: no es de quien llega ahora.
    if (lstat(casa, &st) == 0) return fallo("there is already a folder /home/%s: rename it or choose another name", nombre), false;
    if (!EJECUTAR("useradd", "-m", "-U", "-b", "/home", "-K", "HOME_MODE=0700", "-c", completo, "-s",
                  access("/bin/bash", X_OK) == 0 ? "/bin/bash" : "/bin/sh", nombre)) return false;
    if (poner_clave(r, nombre, clave)) return true;
    EJECUTAR("userdel", "-r", nombre);   // recién hecha: no hay nada suyo
    return false;
}

// La carpeta de quien se quitó, solo para root: su uid puede tocarle a otra cuenta, que la vería.
static void cerrar_carpeta(const KRutas* r, const char* nombre, uid_t uid) {
    char base[PATH_MAX], casa[PATH_MAX + 64];
    struct stat st;
    kcuentas_sistema(r, base);
    snprintf(casa, sizeof casa, "%s/home/%s", base, nombre);
    int fd = open(casa, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    if (fstat(fd, &st) == 0 && (st.st_uid == uid || r->prueba) &&
        (fchmod(fd, 0700) != 0 || (geteuid() == 0 && fchown(fd, 0, 0) != 0)))
        fprintf(stderr, "%s: %s\n", casa, strerror(errno));
    close(fd);
}

static bool hacer(const KRutas* r, const KAcceso* a, const char* que, const char* nombre, int argc, char** argv, const char* clave) {
    KCuenta c;
    char quien[64];
    kinstalador_quien(quien, sizeof quien);
    if (!strcmp(que, "add")) return crear(r, nombre, argc ? argv[0] : "", clave);
    if (!buscar(r, a, nombre, &c)) return fallo("there is no user called \"%s\"", nombre), false;
    if (!strncmp(quien, "remote.", 7) && (!c.corriente || en_sudoers(r, nombre)))
        return fallo("%s can do more than an ordinary user: that can only be done on that computer", nombre), false;
    if (!strcmp(que, "password")) return poner_clave(r, nombre, clave);
    if (!strcmp(que, "unlock")) return EJECUTAR("usermod", "-U", "-e", "", nombre);
    // Lo que sigue quita algo: nadie se deja fuera a sí mismo.
    bool on = argc && !strcmp(argv[0], "on");
    if (!on && !strcmp(quien, nombre)) return fallo("this is your own user: do it from another one"), false;
    // La contraseña no basta: sin la fecha seguiría entrando con una clave de ssh.
    if (!strcmp(que, "lock")) return EJECUTAR("usermod", "-L", "-e", "1", nombre);
    if (!strcmp(que, "admin")) {
        const char* grupo = kcuentas_grupo_admin(r);
        if (!on && strcmp(argv[0], "off")) return fallo("usage: access-user-admin SERIAL NAME on|off"), false;
        if (on == c.administra) return true;
        if (!*grupo) return fallo("this computer has no group of administrators (wheel or sudo)"), false;
        return on ? EJECUTAR("usermod", "-a", "-G", grupo, nombre) : EJECUTAR("usermod", "-r", "-G", grupo, nombre);
    }
    if (!EJECUTAR("userdel", nombre)) return false;
    cerrar_carpeta(r, nombre, c.uid);
    return true;
}

int kinstalador_cuentas(const KRutas* r, const char* orden, int argc, char** argv) {
    static const struct {
        const char *que, *accion;
        int         min, max;   // argumentos tras el nombre
        bool        clave;
    } ORDENES[] = {
        { "add", "user.add", 0, 1, true },         { "password", "user.password", 0, 0, true },
        { "lock", "user.lock", 0, 0, false },      { "unlock", "user.unlock", 0, 0, false },
        { "admin", "user.admin", 1, 1, false },    { "remove", "user.remove", 0, 0, false },
    };
    const char* que = orden + strlen("access-user-");
    size_t i = 0;
    while (i < sizeof ORDENES / sizeof *ORDENES && strcmp(que, ORDENES[i].que)) i++;
    if (i == sizeof ORDENES / sizeof *ORDENES) return fallo("unknown command: %s", orden);
    char* fin = NULL;
    long long serie = argc >= 2 ? strtoll(argv[0], &fin, 10) : 0;
    if (argc < 2 || fin == argv[0] || *fin || argc - 2 < ORDENES[i].min || argc - 2 > ORDENES[i].max) return fallo("usage: %s SERIAL NAME ...", orden);
    const char* nombre = argv[1];
    if (!kcuenta_nombre_vale(nombre)) return fallo("invalid name: \"%.80s\" (lowercase letters, digits, '_' and '-', up to %d)", nombre, KACCESO_CUENTA_MAX - 1);
    // Por la entrada: los argumentos los ve cualquiera de este equipo.
    char leida[CLAVE_MAX + 3] = "";
    const char* clave = g_clave ? g_clave : leida;
    if (ORDENES[i].clave) {
        if (!g_clave && fgets(leida, sizeof leida, stdin)) leida[strcspn(leida, "\n")] = '\0';
        if (!texto_vale(clave, "", CLAVE_MIN, CLAVE_MAX)) {
            explicit_bzero(leida, sizeof leida);
            return fallo("the password must have from %d to %d characters", CLAVE_MIN, CLAVE_MAX);
        }
    }
    KAcceso a;
    if (!kinstalador_acceso_abrir(r, &a)) return 1;
    bool ok = a.serie == serie;
    if (!ok) fallo("the access list changed meanwhile: look at it again");
    ok = ok && hacer(r, &a, que, nombre, argc - 2, argv + 2, clave);
    explicit_bzero(leida, sizeof leida);
    char err[128] = "";
    // Otra contraseña o el grupo de administradores no la encienden ni la apagan.
    bool igual = !strcmp(que, "password") || !strcmp(que, "admin");
    if (ok && !igual && !kacceso_apagar_cuenta(&a, nombre, !strcmp(que, "lock"), err, sizeof err)) {
        fallo("%s", err);
        ok = false;
    }
    ok = ok && kinstalador_acceso_guardar(r, &a, ORDENES[i].accion, nombre);
    kacceso_liberar(&a);
    if (ok) printf("%s %s\n", ORDENES[i].accion, nombre);
    return ok ? 0 : 1;
}
