// Una app instalada en la pantalla de un equipo sin escritorio (docs/implementation/vm-demonio.md, «Apps en la pantalla»).
//
//   kintsugi-installer screen USUARIO     lo arranca kintsugid como root, antes de bajar de usuario, y solo
//                                         si se encendió aquí: kintsugictl access screen on
//
// La app no corre como root: corre como el usuario del demonio, con los grupos de la pantalla y del sonido y sin
// poder escribir más que en /dev. Al teclado no llega. Una cada vez, y acaba con el demonio.
//
// Encargo (descriptor 3): "show\0NOMBRE\0" o "clear\0".
// Respuesta: "S" y el PID, "K" (quitada) o "E" y el motivo. Cuando acaba sola: "X", su código, un espacio y lo último
// que escribió.
#define _GNU_SOURCE
#include "instalador.h"
#include "demonio/confinar.h"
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
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define KINTSUGICTL KINTSUGI_PREFIJO "/bin/kintsugictl"
#define ARCHIVO_MAX (64u * 1024 * 1024)
#define PARAR_MS 2000

static struct {
    pid_t  pid;           // 0: nada
    int    salida;        // lo que escribe
    char   texto[400];    // lo último
    size_t largo;
} A = { .salida = -1 };

static bool responder(int fd, char que, const char* texto) {
    char out[512];
    int n = snprintf(out, sizeof out, "%c%s", que, texto);
    if (n >= (int)sizeof out) n = sizeof out - 1;
    ssize_t r;
    do r = send(fd, out, (size_t)n, MSG_NOSIGNAL); while (r < 0 && errno == EINTR);
    return r >= 0;
}

// El demonio decide quién lo pide; aquí, que siga encendido y que sea lo que instaló el administrador.
static bool comprobar(const KRutas* r, const char* nombre, char* err, size_t err_size) {
    KAcceso a;
    if (!kacceso_abrir(r->acceso, &a, err, err_size)) return false;
    bool encendido = a.pantalla;
    kacceso_liberar(&a);
    if (!encendido) {
        snprintf(err, err_size, "apps on the screen are off (kintsugictl access screen on)");
        return false;
    }
    if (!knombre_valido(nombre)) {
        snprintf(err, err_size, "invalid name");
        return false;
    }
    char ruta[PATH_MAX + 80], hash[65] = "";
    size_t len = 0;
    snprintf(ruta, sizeof ruta, "%s/%s.token", r->scripts, nombre);
    char* texto = kleer_archivo(ruta, 64 * 1024, &len, NULL, 0);
    KToken* t = malloc(sizeof *t);
    bool ok = texto && t;
    if (!ok) snprintf(err, err_size, "there is no installed app called \"%s\"", nombre);
    ok = ok && ktoken_leer(texto, len, r->clave_publica, t, err, err_size);
    free(texto);
    if (ok) {
        snprintf(ruta, sizeof ruta, "%s/%s.kbc", r->scripts, nombre);
        char* kbc = kleer_archivo(ruta, ARCHIVO_MAX, &len, NULL, 0);
        if (kbc) ksha256_hex(kbc, len, hash);
        free(kbc);
        ok = strcmp(t->nombre, nombre) == 0 && strcmp(t->sha256_kbc, hash) == 0;
        if (!ok) snprintf(err, err_size, "\"%s\" is not what was installed: install it again", nombre);
    }
    free(t);
    return ok;
}

static bool bajar(const char* usuario) {
    if (geteuid() != 0 || !*usuario) return true;   // en las pruebas, quien las corre
    const struct passwd* pw = getpwnam(usuario);
    if (!pw || pw->pw_uid == 0) return false;
    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid, grupos[4] = { gid };
    size_t n = 1;
    static const char* const GRUPOS[] = { "video", "render", "audio" };   // no "input": leería el teclado
    for (size_t i = 0; i < sizeof GRUPOS / sizeof *GRUPOS; i++) {
        const struct group* g = getgrnam(GRUPOS[i]);
        if (g) grupos[n++] = g->gr_gid;
    }
    return setgroups(n, grupos) == 0 && setgid(gid) == 0 && setuid(uid) == 0 && setuid(0) != 0;
}

static _Noreturn void ser_la_app(const KRutas* r, const char* usuario, const char* nombre, int empieza, int salida) {
    char espera;
    // Hasta que el demonio sepa su PID: por él le da los permisos de la app sin preguntar.
    if (read(empieza, &espera, 1) != 1) _exit(127);
    int nada = open("/dev/null", O_RDWR);
    dup2(nada, STDIN_FILENO);
    dup2(salida, STDOUT_FILENO);
    dup2(salida, STDERR_FILENO);
    close_range(3, ~0u, 0);
    signal(SIGINT, SIG_DFL);
    setsid();
    const char* programa = r->prueba ? getenv("KINTSUGI_CLI") : NULL;
    if (!programa || !*programa) programa = KINTSUGICTL;
    if (!bajar(usuario) || !kconfinar((const char* const[]){ "/dev", NULL }, NULL, true, false)) {
        fprintf(stderr, "could not change to the user of the daemon\n");
        _exit(126);
    }
    prctl(PR_SET_PDEATHSIG, SIGKILL);   // al final: cambiar de usuario lo borra
    if (getppid() == 1) _exit(126);
    char* entorno[] = { "PATH=/usr/local/bin:/usr/bin:/bin", "HOME=/", "LANG=C.UTF-8", NULL };
    char* args[] = { (char*)programa, "run", (char*)nombre, NULL };
    execve(programa, args, r->prueba ? environ : entorno);
    fprintf(stderr, "%s: %s\n", programa, strerror(errno));
    _exit(127);
}

static void leer_salida(void) {
    char mas[1024];
    ssize_t n = read(A.salida, mas, sizeof mas);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
        close(A.salida);
        A.salida = -1;
        return;
    }
    size_t max = sizeof A.texto - 1, nuevo = (size_t)n > max ? max : (size_t)n;
    size_t queda = A.largo + nuevo > max ? max - nuevo : A.largo;
    memmove(A.texto, A.texto + A.largo - queda, queda);
    memcpy(A.texto + queda, mas + n - nuevo, nuevo);
    A.largo = queda + nuevo;
    A.texto[A.largo] = '\0';
}

// ¿Acabó? Con `codigo`, lo recoge.
static bool acabada(int* codigo) {
    int estado = 0;
    pid_t p = waitpid(A.pid, &estado, WNOHANG);
    if (p == 0 || (p < 0 && errno == EINTR)) return false;
    *codigo = p > 0 && WIFEXITED(estado) ? WEXITSTATUS(estado) : 128 + (p > 0 ? WTERMSIG(estado) : 0);
    while (A.salida >= 0) {
        struct pollfd f = { A.salida, POLLIN, 0 };
        if (poll(&f, 1, 0) <= 0) break;   // un nieto puede tenerla abierta
        leer_salida();
    }
    if (A.salida >= 0) close(A.salida);
    A.salida = -1;
    A.pid = 0;
    return true;
}

static void quitar(void) {
    int codigo;
    if (!A.pid) return;
    kill(A.pid, SIGTERM);
    for (int ms = 0; ms < PARAR_MS; ms += 20) {
        if (acabada(&codigo)) return;
        if (A.salida >= 0) leer_salida();   // que no se quede parada escribiendo
        nanosleep(&(struct timespec){ 0, 20 * 1000000L }, NULL);
    }
    kill(A.pid, SIGKILL);
    while (!acabada(&codigo)) nanosleep(&(struct timespec){ 0, 5 * 1000000L }, NULL);
}

static bool poner(const KRutas* r, const char* usuario, int fd, const char* nombre) {
    char err[320] = "it could not be done";
    int empieza[2], salida[2];
    if (A.pid) return responder(fd, 'E', "another app is already on the screen");
    if (!comprobar(r, nombre, err, sizeof err)) return responder(fd, 'E', err);
    if (pipe2(empieza, O_CLOEXEC) != 0) return responder(fd, 'E', err);
    if (pipe2(salida, O_CLOEXEC) != 0) {
        close(empieza[0]);
        close(empieza[1]);
        return responder(fd, 'E', err);
    }
    pid_t pid = fork();
    if (pid == 0) {
        close(empieza[1]);
        ser_la_app(r, usuario, nombre, empieza[0], salida[1]);
    }
    close(empieza[0]);
    close(salida[1]);
    if (pid < 0) {
        close(empieza[1]);
        close(salida[0]);
        return responder(fd, 'E', err);
    }
    fcntl(salida[0], F_SETFL, O_NONBLOCK);
    A.pid = pid;
    A.salida = salida[0];
    A.largo = 0;
    A.texto[0] = '\0';
    snprintf(err, sizeof err, "%d", (int)pid);
    bool ok = responder(fd, 'S', err);
    if (ok) ok = write(empieza[1], "", 1) == 1;
    close(empieza[1]);
    return ok;
}

int kinstalador_pantalla(const KRutas* r, const char* usuario) {
    const int fd = 3;
    int tipo = 0;
    socklen_t largo = sizeof tipo;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &tipo, &largo) != 0 || tipo != SOCK_SEQPACKET)
        return kinstalador_fallo("screen is started by kintsugid");
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    prctl(PR_SET_DUMPABLE, 0);
    signal(SIGINT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    for (bool sigue = true; sigue;) {
        struct pollfd f[2] = { { fd, POLLIN, 0 }, { A.salida, POLLIN, 0 } };
        if (poll(f, 2, A.pid ? 200 : -1) < 0 && errno != EINTR) break;
        if (A.salida >= 0 && f[1].revents) leer_salida();
        int codigo;
        if (A.pid && acabada(&codigo)) {
            char fin[460];
            snprintf(fin, sizeof fin, "%d %s", codigo, A.texto);
            if (!responder(fd, 'X', fin)) break;
        }
        if (!f[0].revents) continue;
        char encargo[KNOMBRE_MAX + 16];
        ssize_t n = recv(fd, encargo, sizeof encargo - 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;   // el demonio terminó
        encargo[n] = '\0';
        size_t orden = strlen(encargo) + 1;
        if (!strcmp(encargo, "show") && orden < (size_t)n) {
            sigue = poner(r, usuario, fd, encargo + orden);
        } else if (!strcmp(encargo, "clear")) {
            quitar();
            sigue = responder(fd, 'K', "");
        } else {
            sigue = responder(fd, 'E', "it could not be done");
        }
    }
    quitar();
    return 0;
}
