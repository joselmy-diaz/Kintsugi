// Quitar un plugin instalado: `kintsugi-installer plugin-remove NOMBRE` (kintsugictl plugin remove). Corre con root.
//
// Borra lo que dejó al instalarse en la carpeta de los plugins: NOMBRE.plugin, libNOMBRE.so y la carpeta NOMBRE/.
// Los de Kintsugi (fs, admin...) no tienen descriptor, y sin él no se toca nada. Solo se hace en el propio equipo.
#define _GNU_SOURCE
#include "instalador.h"
#include "config.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define fallo kinstalador_fallo
#define HONDO 32               // carpetas una dentro de otra
#define DESCRIPTOR_MAX 4096

// Borra lo que hay en base/nombre sin seguir enlaces. Lo que no está, ya está quitado.
static bool borrar(int base, const char* nombre, int nivel) {
    if (unlinkat(base, nombre, 0) == 0 || errno == ENOENT) return true;
    if (errno != EISDIR && errno != EPERM) return false;
    int fd = nivel < HONDO ? openat(base, nombre, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    DIR* d = fd < 0 ? NULL : fdopendir(fd);
    if (!d) {
        if (fd >= 0) close(fd);
        return false;
    }
    bool ok = true;
    const struct dirent* e;
    while (ok && (e = readdir(d)))
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) ok = borrar(fd, e->d_name, nivel + 1);
    closedir(d);
    return ok && unlinkat(base, nombre, AT_REMOVEDIR) == 0;
}

// El proceso que ejecuta un programa de `carpeta`, o 0. Quitar el de un servicio en marcha lo dejaría roto al reiniciar.
static long en_marcha(const char* carpeta) {
    DIR* d = opendir("/proc");
    const struct dirent* e;
    size_t n = strlen(carpeta);
    long pid = 0;
    while (d && !pid && (e = readdir(d))) {
        char enlace[300], exe[PATH_MAX];
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        snprintf(enlace, sizeof enlace, "/proc/%s/exe", e->d_name);
        ssize_t largo = readlink(enlace, exe, sizeof exe - 1);
        if (largo <= 0) continue;
        exe[largo] = '\0';
        if (strncmp(exe, carpeta, n) == 0 && exe[n] == '/') pid = strtol(e->d_name, NULL, 10);
    }
    if (d) closedir(d);
    return pid;
}

// Otro plugin cuyas órdenes o plantillas están en la carpeta de este: su nombre en `otro`.
static bool lo_usa_otro(int base, const char* nombre, char otro[NAME_MAX + 1]) {
    char propio[KNOMBRE_MAX + 16], buscado[KNOMBRE_MAX + 4], texto[DESCRIPTOR_MAX + 1];
    snprintf(propio, sizeof propio, "%s.plugin", nombre);
    snprintf(buscado, sizeof buscado, " %s/", nombre);
    int copia = openat(base, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* d = copia < 0 ? NULL : fdopendir(copia);
    bool usado = false;
    const struct dirent* e;
    while (d && !usado && (e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n < 8 || strcmp(e->d_name + n - 7, ".plugin") != 0 || strcmp(e->d_name, propio) == 0) continue;
        int fd = openat(base, e->d_name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        ssize_t leido = fd < 0 ? 0 : read(fd, texto, DESCRIPTOR_MAX);
        if (fd >= 0) close(fd);
        texto[leido > 0 ? leido : 0] = '\0';
        usado = strstr(texto, buscado) != NULL;
        if (usado) snprintf(otro, NAME_MAX + 1, "%.*s", (int)(n - 7), e->d_name);
    }
    if (d) closedir(d);
    else if (copia >= 0) close(copia);
    return usado;
}

int kinstalador_quitar_plugin(const KRutas* r, const char* nombre) {
    char carpeta[PATH_MAX], archivo[KNOMBRE_MAX + 16], real[PATH_MAX], otro[NAME_MAX + 1];
    if (r->prueba) snprintf(carpeta, sizeof carpeta, "%.*s/plugins", PATH_MAX - 16, r->datos);
    else snprintf(carpeta, sizeof carpeta, "%s", PLUGINS_DIR);
    int base = open(carpeta, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (base < 0) return fallo("%s: %s", carpeta, strerror(errno));
    int salida = 1;
    struct stat st;
    snprintf(archivo, sizeof archivo, "%s.plugin", nombre);
    if (fstatat(base, archivo, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(archivo, sizeof archivo, "lib%s.so", nombre);
        if (fstatat(base, archivo, &st, AT_SYMLINK_NOFOLLOW) == 0) fallo("\"%s\" is part of Kintsugi: it cannot be removed", nombre);
        else fallo("there is no plugin called \"%s\" in %s", nombre, carpeta);
        goto fin;
    }
    if (lo_usa_otro(base, nombre, otro)) {
        fallo("the plugin \"%s\" uses files of \"%s\": remove it first", otro, nombre);
        goto fin;
    }
    char programas[PATH_MAX];
    if (realpath(carpeta, real) && snprintf(programas, sizeof programas, "%s/%s", real, nombre) < (int)sizeof programas) {
        long pid = en_marcha(programas);
        if (pid) {
            fallo("a program of \"%s\" is running (process %ld): stop it first", nombre, pid);
            goto fin;
        }
    }
    // El descriptor, lo último: si algo falla antes, se puede pedir otra vez.
    const char* const FORMAS[] = { "lib%s.so", "%s", "%s.plugin" };
    for (size_t i = 0; i < sizeof FORMAS / sizeof *FORMAS; i++) {
        snprintf(archivo, sizeof archivo, FORMAS[i], nombre);
        if (borrar(base, archivo, 0)) continue;
        fallo("%s/%s: %s", carpeta, archivo, strerror(errno));
        goto fin;
    }
    printf("removed plugin %s\n", nombre);
    salida = 0;
fin:
    close(base);
    return salida;
}
