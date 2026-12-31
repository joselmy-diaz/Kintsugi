// El usuario de la pasarela y su archivo (ver demonio/pasarela.h). Lo enlazan
// kintsugid y kintsugi-installer: sin la VM ni su registro.
#define _GNU_SOURCE
#include "demonio/pasarela.h"
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

long kpasarela_uid(const char* usuario) {
    char* fin = NULL;
    long uid = strtol(usuario, &fin, 10);
    if (fin == usuario || *fin) {
        struct passwd* pw = getpwnam(usuario);
        uid = pw ? (long)pw->pw_uid : -1;
    }
    return uid > 0 ? uid : -1;
}

// "  gateway_user = NOMBRE  ": 1 si lo dice, 0 si la línea no dice nada, -1 si no vale.
static int leer_linea(char* linea, char usuario[KPASARELA_USUARIO_MAX]) {
    static const char BLANCO[] = " \t\r\n";
    linea += strspn(linea, BLANCO);
    if (!*linea || *linea == '#') return 0;
    size_t n = strcspn(linea, " \t\r\n=");
    if (n != strlen("gateway_user") || strncmp(linea, "gateway_user", n) != 0) return -1;
    linea += n + strspn(linea + n, BLANCO);
    if (*linea != '=') return -1;
    linea++;
    linea += strspn(linea, BLANCO);
    n = strcspn(linea, BLANCO);
    if (n == 0 || n >= KPASARELA_USUARIO_MAX || linea[n + strspn(linea + n, BLANCO)]) return -1;
    memcpy(usuario, linea, n);
    usuario[n] = '\0';
    return 1;
}

int kpasarela_conf_leer(const char* ruta, uid_t dueno, char usuario[KPASARELA_USUARIO_MAX], char* err, size_t err_size) {
    int fd = open(ruta, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return 0;
        ERR("%s: %s", ruta, errno == ELOOP ? "it is a link" : strerror(errno));
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != dueno || (st.st_mode & 022)) {
        ERR("%s: it must be a regular file of %s that nobody else can write", ruta, dueno == 0 ? "root" : "this user");
        close(fd);
        return -1;
    }
    FILE* f = fdopen(fd, "r");
    if (!f) {
        close(fd);
        ERR("%s: %s", ruta, strerror(errno));
        return -1;
    }
    char linea[256];
    int dichos = 0, n = 0;
    while (dichos >= 0 && fgets(linea, sizeof linea, f)) {
        n++;
        int r = leer_linea(linea, usuario);
        dichos = r < 0 || dichos + r > 1 ? -1 : dichos + r;
    }
    fclose(f);
    if (dichos == 1) return 1;
    if (dichos < 0) ERR("%s:%d: expected one line  gateway_user = NAME", ruta, n);
    else ERR("%s: it has no  gateway_user = NAME", ruta);
    return -1;
}
