// Ver demonio/confinar.h. Landlock va en el propio demonio (y no solo en el
// servicio de systemd) para que valga igual con dinit.
#define _GNU_SOURCE
#include "demonio/confinar.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>
#endif
#endif

#if defined(LANDLOCK_CREATE_RULESET_VERSION) && defined(SYS_landlock_create_ruleset)

// Todo lo que cambia el sistema de archivos (ABI 1).
#define ESCRIBIR (LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE | \
                  LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG | \
                  LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK | \
                  LANDLOCK_ACCESS_FS_MAKE_SYM)

static bool permitir(int reglas, const char* ruta, uint64_t acceso) {
    int fd = open(ruta, O_PATH | O_CLOEXEC);
    if (fd < 0) return false;
    struct landlock_path_beneath_attr regla = { .allowed_access = acceso, .parent_fd = fd };
    bool ok = syscall(SYS_landlock_add_rule, reglas, LANDLOCK_RULE_PATH_BENEATH, &regla, 0) == 0;
    int e = errno;
    close(fd);
    errno = e;
    return ok;
}

static bool confinar_archivos(const char* const* carpetas, const char* const* compartidas, bool ejecutar, bool dispositivos) {
    long abi = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 1) {
        fprintf(stderr, "kintsugi: this kernel has no Landlock; the daemon can write wherever its user can\n");
        return true;
    }
    uint64_t escribir = ESCRIBIR;
    uint64_t mover = 0;   // de una carpeta a otra; sin permitirlo, no se puede en ninguna
#ifdef LANDLOCK_ACCESS_FS_REFER
    if (abi >= 2) mover = LANDLOCK_ACCESS_FS_REFER;
#endif
#ifdef LANDLOCK_ACCESS_FS_TRUNCATE
    if (abi >= 3) escribir |= LANDLOCK_ACCESS_FS_TRUNCATE;
#endif
    struct landlock_ruleset_attr attr = {
        .handled_access_fs = escribir | mover | (ejecutar ? 0 : LANDLOCK_ACCESS_FS_EXECUTE),
    };
    int reglas = (int)syscall(SYS_landlock_create_ruleset, &attr, sizeof attr, 0);
    bool ok = reglas >= 0;
    const char* donde = "ruleset";
    for (size_t i = 0; ok && carpetas[i]; i++) ok = permitir(reglas, donde = carpetas[i], escribir);
    for (size_t i = 0; ok && compartidas && compartidas[i]; i++)
        if (!permitir(reglas, compartidas[i], escribir | mover))
            fprintf(stderr, "kintsugi: %s is shared but cannot be changed: %s\n", compartidas[i], strerror(errno));
    if (ok) ok = permitir(reglas, donde = dispositivos ? "/dev" : "/dev/null", LANDLOCK_ACCESS_FS_WRITE_FILE);
    if (ok) ok = syscall(SYS_landlock_restrict_self, reglas, 0) == 0;
    if (!ok) fprintf(stderr, "kintsugi: could not limit the daemon to its folders (%s): %s\n", donde, strerror(errno));
    if (reglas >= 0) close(reglas);
    return ok;
}

#else

static bool confinar_archivos(const char* const* carpetas, const char* const* compartidas, bool ejecutar, bool dispositivos) {
    (void)carpetas; (void)compartidas; (void)ejecutar; (void)dispositivos;
    return true;
}

#endif

bool kconfinar(const char* const* carpetas, const char* const* compartidas, bool ejecutar, bool dispositivos) {
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        fprintf(stderr, "kintsugi: no_new_privs: %s\n", strerror(errno));
        return false;
    }
    return confinar_archivos(carpetas, compartidas, ejecutar, dispositivos);
}
