// Los cambios que pide un administrador desde otro equipo (`admin change`; docs/implementation/administrador.md).
//
//   kintsugi-installer serve        lo arranca kintsugid como root, antes de bajar de usuario, y
//                                   solo si se encendió aquí: kintsugictl access admin on
//
// Corre con root y no se fía del demonio: por el descriptor 3 llega el token de quien lo pide, y aquí se
// comprueba su firma, que siga guardado, que access.json le dé `admin` y que siga encendido. Solo hace
// REMOTAS. Cada encargo, en un proceso hijo con un tiempo: los candados duran lo que él.
//
// Encargo: TOKEN\0ORDEN\0ARGUMENTO\0...   Respuesta: "0" o "1", y el motivo.
#define _GNU_SOURCE
#include "instalador.h"
#include "demonio/token.h"
#include "utils/base64.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define fallo kinstalador_fallo
#define ENCARGO_MAX (128u * 1024)
#define PARTES_MAX (2 * KPERMISOS_MAX + 8)
#define PLAZO_S 20

// Ni instalar, ni compartir carpetas, ni este interruptor: eso, en el equipo. De la
// pasarela, solo renovar el certificado con la clave que tiene: nadie tiene que emparejarse otra vez.
static const char* const REMOTAS[] = {
    "access-permissions", "access-groups", "access-enable", "access-disable", "access-group", "access-group-remove",
    "access-unshare", "remote-remove", "permissions", "remove", "gateway-renew",
};

// Añadir equipos y cuentas de Linux: solo con su propio interruptor (kintsugictl users remote on). En estas la
// contraseña va la última y no sale de este proceso y de la entrada de chpasswd.
static const char* const DE_USUARIOS[] = {
    "remote-add", "access-user-add", "access-user-password", "access-user-lock", "access-user-unlock", "access-user-remove",
};

#define ESTA(orden, lista) esta(orden, lista, sizeof lista / sizeof *lista)
static bool esta(const char* orden, const char* const lista[], size_t n) {
    for (size_t i = 0; i < n; i++)
        if (strcmp(orden, lista[i]) == 0) return true;
    return false;
}

bool kinstalador_puede_administrar(const KAcceso* a, const char* nombre) {
    const KPersona* p = kacceso_persona(a, nombre);
    KPermiso todos[KPERMISOS_MAX];
    size_t n = 0;
    return a->admin_remoto && p && p->activa && kacceso_permisos(a, p, todos, &n) &&
           kpermiso_cubre(todos, n, KPERMISO_ADMIN, "");
}

bool kinstalador_llave(const KRutas* r, const char* b64, char nombre[KNOMBRE_MAX + 1], char* err, size_t err_size) {
    size_t len = 0, cuerpo = 0, guardado_len = 0;
    char ruta[PATH_MAX + 80];
    snprintf(err, err_size, "the key is not valid");
    char* texto = base64_decode(b64, &len);
    KTokenRemoto t;
    bool ok = texto && ktoken_remoto_leer(texto, len, r->clave_publica, &t, &cuerpo, err, err_size);
    if (ok && t.caduca <= (int64_t)time(NULL)) {
        ok = false;
        snprintf(err, err_size, "the key expired");
    }
    if (ok) {
        snprintf(ruta, sizeof ruta, "%s/%s.json", r->remoto, t.nombre);
        char* guardado = kleer_archivo(ruta, KTOKEN_REMOTO_TEXTO_MAX, &guardado_len, NULL, 0);
        while (guardado && guardado_len && strchr("\r\n", guardado[guardado_len - 1])) guardado_len--;
        ok = guardado && guardado_len == cuerpo && memcmp(guardado, texto, cuerpo) == 0;
        if (!ok) snprintf(err, err_size, "the key was removed or replaced");
        free(guardado);
    }
    free(texto);
    if (ok) snprintf(nombre, KNOMBRE_MAX + 1, "%s", t.nombre);
    return ok;
}

// El nombre de quien lo pide, si su llave vale y es administrador ahora.
static bool comprobar(const KRutas* r, const char* b64, bool usuarios, char nombre[KNOMBRE_MAX + 1]) {
    char err[256];
    KAcceso a;
    bool ok = kinstalador_llave(r, b64, nombre, err, sizeof err);
    if (ok && (ok = kacceso_abrir(r->acceso, &a, err, sizeof err))) {
        bool encendido = a.admin_remoto;
        ok = kinstalador_puede_administrar(&a, nombre);
        if (!ok) snprintf(err, sizeof err, "%s", encendido ? "that needs the permission admin, in the access list of this computer"
                                                          : "changes from other computers are off (kintsugictl access admin on)");
        else if (usuarios && !a.usuarios_remotos) {
            ok = false;
            snprintf(err, sizeof err, "adding users from other computers is off (kintsugictl users remote on)");
        }
        kacceso_liberar(&a);
    }
    if (!ok) fallo("%s", err);
    return ok;
}

// En el proceso hijo.
static int hacer(const KRutas* r, int argc, char** argv) {
    char nombre[KNOMBRE_MAX + 1], por[KNOMBRE_MAX + 8];
    bool usuarios = argc >= 3 && ESTA(argv[1], DE_USUARIOS);
    if (argc < 3 || !(usuarios || ESTA(argv[1], REMOTAS)) || (!strcmp(argv[1], "gateway-renew") && strcmp(argv[2], "same-key") != 0)) return fallo("that can only be done on that computer");
    if (!comprobar(r, argv[0], usuarios, nombre)) return 1;
    explicit_bzero(argv[0], strlen(argv[0]));
    snprintf(por, sizeof por, "remote.%s", nombre);
    kinstalador_por(por);
    const char* orden = argv[1];
    // Quien administra no se cambia a sí mismo: ni se deja fuera ni se da más.
    const char* objetivo = strncmp(orden, "access-", 7) == 0 ? (argc > 3 ? argv[3] : "") : argv[2];
    bool de_persona = !strcmp(orden, "remote-remove") || !strcmp(orden, "remote-add") || !strcmp(orden, "access-permissions") || !strcmp(orden, "access-groups") ||
                      !strcmp(orden, "access-enable") || !strcmp(orden, "access-disable");
    if (de_persona && strcmp(objetivo, nombre) == 0) return fallo("a computer cannot change its own access: do it on that computer");
    if (!strcmp(orden, "permissions"))
        for (int i = 3; i < argc; i += 2)   // `admin` no los cubre: no se da lo que no se tiene
            if (strncmp(argv[i], "memory.", 7) == 0) return fallo("%s can only be given on that computer", argv[i]);
    kinstalador_clave("");   // aquí nunca se lee de la entrada: es la del demonio
    if (!strcmp(orden, "access-user-add") || !strcmp(orden, "access-user-password")) kinstalador_clave(argv[--argc]);
    return kinstalador_orden(argc - 1, argv + 1);
}

static bool responder(int fd, int codigo, const char* texto, size_t len) {
    char out[4100];
    if (len > sizeof out - 1) len = sizeof out - 1;
    out[0] = codigo == 0 ? '0' : '1';
    memcpy(out + 1, texto, len);
    ssize_t n;
    do n = send(fd, out, len + 1, MSG_NOSIGNAL); while (n < 0 && errno == EINTR);
    return n >= 0;
}

static bool atender(const KRutas* r, int fd, char* encargo, size_t len) {
    static const char MAL[] = "it could not be done";
    char* partes[PARTES_MAX + 1] = { NULL };
    int n = 0, salida[2];
    if (len == 0 || encargo[len - 1] != '\0') return responder(fd, 1, MAL, sizeof MAL - 1);
    for (char* p = encargo; p < encargo + len; p += strlen(p) + 1) {
        if (n == PARTES_MAX) return responder(fd, 1, MAL, sizeof MAL - 1);
        partes[n++] = p;
    }
    if (pipe2(salida, O_CLOEXEC) != 0) return responder(fd, 1, MAL, sizeof MAL - 1);
    pid_t hijo = fork();
    if (hijo == 0) {
        close(fd);
        alarm(PLAZO_S);
        dup2(salida[1], STDOUT_FILENO);
        dup2(salida[1], STDERR_FILENO);
        int codigo = hacer(r, n, partes);
        fflush(NULL);
        _exit(codigo);
    }
    close(salida[1]);
    char texto[4096];
    size_t hay = 0;
    int estado = 1;
    for (ssize_t m; hijo > 0 && hay < sizeof texto;) {
        m = read(salida[0], texto + hay, sizeof texto - hay);
        if (m < 0 && errno == EINTR) continue;
        if (m <= 0) break;
        hay += (size_t)m;
    }
    close(salida[0]);
    while (hijo > 0 && waitpid(hijo, &estado, 0) < 0 && errno == EINTR) {}
    bool bien = hijo > 0 && WIFEXITED(estado) && WEXITSTATUS(estado) == 0;
    if (!bien && !hay) return responder(fd, 1, MAL, sizeof MAL - 1);
    return responder(fd, bien ? 0 : 1, texto, hay);
}

int kinstalador_servir(const KRutas* r) {
    const int fd = 3;
    int tipo = 0;
    socklen_t largo = sizeof tipo;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &tipo, &largo) != 0 || tipo != SOCK_SEQPACKET)
        return fallo("serve is started by kintsugid");
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    prctl(PR_SET_DUMPABLE, 0);
    signal(SIGINT, SIG_IGN);   // Ctrl+C en una terminal: acaba cuando acaba el demonio
    char* encargo = malloc(ENCARGO_MAX);
    if (!encargo) return fallo("out of memory");
    for (;;) {
        struct iovec v = { encargo, ENCARGO_MAX };
        struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
        ssize_t n = recvmsg(fd, &m, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;   // el demonio terminó
        bool sigue = m.msg_flags & MSG_TRUNC ? responder(fd, 1, "too long", 8) : atender(r, fd, encargo, (size_t)n);
        explicit_bzero(encargo, (size_t)n);
        if (!sigue) break;
    }
    free(encargo);
    return 0;
}
