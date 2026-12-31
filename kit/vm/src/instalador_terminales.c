// Las terminales que se abren desde otro equipo (docs/implementation/vm-demonio.md, «Una terminal desde otro equipo»).
//
//   kintsugi-installer terminal USUARIO   lo arranca kintsugid como root, antes de bajar de usuario, y solo si se
//                                         encendió aquí: kintsugictl access terminal on
//
// No se fía del demonio, como instalador_remoto.c: por el descriptor 3 llega el token de quien la pide, y aquí se
// comprueban su firma, que siga guardado, su permiso y que siga encendido. La shell corre como la cuenta que se
// eligió al encenderlo, nunca como root ni como el usuario del demonio (USUARIO). El demonio solo recibe el lado
// de fuera del pseudo-terminal: al cerrarlo, la shell recibe SIGHUP.
//
// Encargo: TOKEN\0CONEXIÓN\0COLUMNAS\0FILAS\0
// Respuesta: "S" CONEXIÓN " " PID " " CUENTA, con el descriptor; o "E" CONEXIÓN " " y el motivo. Cuando una
// acaba: "X" PID " " y su código.
#define _GNU_SOURCE
#include "instalador.h"
#include "demonio/token.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define ENCARGO_MAX 8192
#define PARTES 4

const struct passwd* kinstalador_cuenta(const char* cuenta, char* err, size_t err_size) {
    const struct passwd* pw = cuenta && *cuenta && strlen(cuenta) < KACCESO_CUENTA_MAX ? getpwnam(cuenta) : NULL;
    const char* shell = pw && pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
    const char* corto = strrchr(shell, '/');
    corto = corto ? corto + 1 : shell;
    if (!pw) snprintf(err, err_size, "there is no user called \"%.64s\" on this computer", cuenta ? cuenta : "");
    else if (pw->pw_uid == 0) snprintf(err, err_size, "a terminal from another computer cannot be of root: choose another user");
    else if (!strcmp(corto, "nologin") || !strcmp(corto, "false"))
        snprintf(err, err_size, "the user %.64s cannot log in (its shell is %.128s)", cuenta, shell);
    else return pw;
    return NULL;
}

static bool responder(int fd, const char* texto, int adjunto) {
    struct iovec v = { (void*)texto, strlen(texto) };
    union {
        struct cmsghdr cabecera;
        char           sitio[CMSG_SPACE(sizeof(int))];
    } u = { 0 };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
    if (adjunto >= 0) {
        m.msg_control = u.sitio;
        m.msg_controllen = sizeof u.sitio;
        struct cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &adjunto, sizeof adjunto);
    }
    ssize_t n;
    do n = sendmsg(fd, &m, MSG_NOSIGNAL); while (n < 0 && errno == EINTR);
    return n >= 0;
}

// La cuenta de la terminal, si quien la pide tiene la llave, el permiso y está encendido.
static const struct passwd* comprobar(const KRutas* r, const char* llave, const char* demonio, char* err, size_t err_size) {
    char nombre[KNOMBRE_MAX + 1];
    KAcceso a;
    if (!kinstalador_llave(r, llave, nombre, err, err_size) || !kacceso_abrir(r->acceso, &a, err, err_size)) return NULL;
    const KPersona* p = kacceso_persona(&a, nombre);
    KPermiso todos[KPERMISOS_MAX];
    size_t n = 0;
    const struct passwd* pw = NULL;
    if (!a.terminal[0]) {
        snprintf(err, err_size, "terminals from other computers are off (kintsugictl access terminal on)");
    } else if (!p || !p->activa || !kacceso_permisos(&a, p, todos, &n) || !kpermiso_cubre(todos, n, KPERMISO_TERMINAL, "")) {
        snprintf(err, err_size, "that needs the permission " KPERMISO_TERMINAL ", in the access list of this computer");
    } else {
        pw = kinstalador_cuenta(a.terminal, err, err_size);
        if (pw && *demonio && strcmp(pw->pw_name, demonio) == 0) {
            snprintf(err, err_size, "a terminal cannot be of the user of the daemon");
            pw = NULL;
        }
        if (pw && geteuid() != 0 && pw->pw_uid != geteuid()) {
            snprintf(err, err_size, "without root, a terminal can only be of who runs the daemon");
            pw = NULL;
        }
    }
    kacceso_liberar(&a);
    return pw;
}

// El idioma del equipo: lo que pondría al entrar.
static void idioma(char* out, size_t size) {
    static const char* const ARCHIVOS[] = { "/etc/locale.conf", "/etc/default/locale" };
    snprintf(out, size, "LANG=C.UTF-8");
    for (size_t i = 0; i < sizeof ARCHIVOS / sizeof *ARCHIVOS; i++) {
        FILE* f = fopen(ARCHIVOS[i], "re");
        char linea[128];
        while (f && fgets(linea, sizeof linea, f)) {
            char valor[64];
            if (sscanf(linea, "LANG=\"%63[A-Za-z0-9_.@-]", valor) == 1 || sscanf(linea, "LANG=%63[A-Za-z0-9_.@-]", valor) == 1)
                snprintf(out, size, "LANG=%s", valor);
        }
        if (f) {
            fclose(f);
            return;
        }
    }
}

static _Noreturn void ser_la_shell(const KRutas* r, const struct passwd* pw, int esclavo) {
    char home[PATH_MAX + 8], usuario[80], login[80], shell_env[PATH_MAX + 8], lang[80], nombre[PATH_MAX + 2];
    const char* casa = pw->pw_dir && *pw->pw_dir ? pw->pw_dir : "/";
    const char* shell = pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
    if (r->prueba) {   // en las pruebas, ni la shell ni la carpeta de quien las corre
        if (getenv("KINTSUGI_SHELL")) shell = getenv("KINTSUGI_SHELL");
        if (getenv("HOME")) casa = getenv("HOME");
    }
    snprintf(home, sizeof home, "HOME=%s", casa);
    snprintf(usuario, sizeof usuario, "USER=%s", pw->pw_name);
    snprintf(login, sizeof login, "LOGNAME=%s", pw->pw_name);
    snprintf(shell_env, sizeof shell_env, "SHELL=%s", shell);
    idioma(lang, sizeof lang);
    const char* corto = strrchr(shell, '/');
    snprintf(nombre, sizeof nombre, "-%s", corto ? corto + 1 : shell);   // una shell de entrada
    char* entorno[] = { home, usuario, login, shell_env, lang, "TERM=xterm-256color", "COLORTERM=truecolor",
                        "PATH=/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin", NULL };
    char* args[] = { nombre, NULL };

    setsid();
    if (ioctl(esclavo, TIOCSCTTY, 0) != 0) _exit(126);
    dup2(esclavo, STDIN_FILENO);
    dup2(esclavo, STDOUT_FILENO);
    dup2(esclavo, STDERR_FILENO);
    close_range(3, ~0u, 0);
    for (int s = 1; s < NSIG; s++) signal(s, SIG_DFL);
    sigset_t nada;
    sigemptyset(&nada);
    sigprocmask(SIG_SETMASK, &nada, NULL);
    umask(022);
    if (geteuid() == 0 && (initgroups(pw->pw_name, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0 ||
                           setuid(0) == 0)) {
        fprintf(stderr, "could not change to the user %s\n", pw->pw_name);
        _exit(126);
    }
    if (chdir(casa) != 0 && chdir("/") != 0) _exit(126);   // ya como la cuenta
    execve(shell, args, entorno);
    fprintf(stderr, "%s: %s\n", shell, strerror(errno));
    _exit(127);
}

// El pseudo-terminal, con su lado de dentro ya de la cuenta. false sin dejar nada abierto.
static bool pseudoterminal(const struct passwd* pw, int cols, int filas, int* maestro, int* esclavo) {
    char ruta[128];
    *esclavo = -1;
    *maestro = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    bool ok = *maestro >= 0 && grantpt(*maestro) == 0 && unlockpt(*maestro) == 0 && ptsname_r(*maestro, ruta, sizeof ruta) == 0 &&
              (*esclavo = open(ruta, O_RDWR | O_NOCTTY | O_CLOEXEC)) >= 0;
    struct winsize t = { .ws_row = (unsigned short)filas, .ws_col = (unsigned short)cols };
    ok = ok && ioctl(*maestro, TIOCSWINSZ, &t) == 0 && (geteuid() != 0 || fchown(*esclavo, pw->pw_uid, (gid_t)-1) == 0);
    if (ok) return true;
    if (*maestro >= 0) close(*maestro);
    if (*esclavo >= 0) close(*esclavo);
    return false;
}

static bool numero(const char* texto, int min, int max, int* out) {
    char* fin = NULL;
    long v = strtol(texto, &fin, 10);
    *out = (int)v;
    return fin != texto && !*fin && v >= min && v <= max;
}

static bool abrir(const KRutas* r, const char* demonio, int fd, char* encargo, size_t len) {
    char* partes[PARTES] = { "", "0", "", "" };
    char err[320] = "it could not be done", texto[400];
    int n = 0, cols = 0, filas = 0, maestro, esclavo;
    if (len && encargo[len - 1] == '\0')
        for (char* p = encargo; p < encargo + len; p += strlen(p) + 1, n++)
            if (n < PARTES) partes[n] = p;
    const struct passwd* pw = NULL;
    if (n == PARTES && numero(partes[2], KTERMINAL_MIN, KTERMINAL_COLUMNAS_MAX, &cols) && numero(partes[3], KTERMINAL_MIN, KTERMINAL_FILAS_MAX, &filas))
        pw = comprobar(r, partes[0], demonio, err, sizeof err);
    pid_t pid = -1;
    if (pw && pseudoterminal(pw, cols, filas, &maestro, &esclavo)) {
        pid = fork();
        if (pid == 0) ser_la_shell(r, pw, esclavo);
        close(esclavo);
        if (pid < 0) close(maestro);
    } else if (pw) {
        snprintf(err, sizeof err, "could not open a terminal: %s", strerror(errno));
    }
    if (pid < 0) {
        snprintf(texto, sizeof texto, "E%.20s %s", partes[1], err);
        return responder(fd, texto, -1);
    }
    snprintf(texto, sizeof texto, "S%.20s %d %s", partes[1], (int)pid, pw->pw_name);
    bool ok = responder(fd, texto, maestro);
    close(maestro);
    return ok;
}

// Las que acabaron. false si el demonio ya no está.
static bool recoger(int fd) {
    int estado;
    for (pid_t pid; (pid = waitpid(-1, &estado, WNOHANG)) > 0;) {
        char texto[64];
        snprintf(texto, sizeof texto, "X%d %d", (int)pid, WIFEXITED(estado) ? WEXITSTATUS(estado) : 128 + WTERMSIG(estado));
        if (!responder(fd, texto, -1)) return false;
    }
    return true;
}

int kinstalador_terminales(const KRutas* r, const char* demonio) {
    const int fd = 3;
    int tipo = 0;
    socklen_t largo = sizeof tipo;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &tipo, &largo) != 0 || tipo != SOCK_SEQPACKET)
        return kinstalador_fallo("terminal is started by kintsugid");
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    prctl(PR_SET_DUMPABLE, 0);
    signal(SIGINT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    sigset_t hijos;
    sigemptyset(&hijos);
    sigaddset(&hijos, SIGCHLD);
    sigprocmask(SIG_BLOCK, &hijos, NULL);
    int avisos = signalfd(-1, &hijos, SFD_CLOEXEC | SFD_NONBLOCK);
    if (avisos < 0) return kinstalador_fallo("signalfd: %s", strerror(errno));
    for (bool sigue = true; sigue;) {
        struct pollfd f[2] = { { fd, POLLIN, 0 }, { avisos, POLLIN, 0 } };
        if (poll(f, 2, -1) < 0 && errno != EINTR) break;
        if (f[1].revents) {
            struct signalfd_siginfo s;
            while (read(avisos, &s, sizeof s) > 0) {}
            sigue = recoger(fd);
        }
        if (!sigue || !f[0].revents) continue;
        char encargo[ENCARGO_MAX];
        ssize_t n = recv(fd, encargo, sizeof encargo, MSG_TRUNC);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;   // el demonio terminó, y con él su lado de cada terminal
        sigue = abrir(r, demonio, fd, encargo, n > (ssize_t)sizeof encargo ? 0 : (size_t)n);
        explicit_bzero(encargo, sizeof encargo);
    }
    close(avisos);
    return 0;
}
