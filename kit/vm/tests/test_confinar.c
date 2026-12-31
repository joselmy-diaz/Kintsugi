// El demonio confinado (src/demonio/confinar.c): escribe en sus carpetas, lee
// lo demás y no escribe ni ejecuta nada fuera. En un proceso hijo: no se deshace.
#include "demonio/confinar.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int fallos;
static void check(const char* que, bool bien) {
    printf("  %s %s\n", bien ? "ok  " : "FAIL", que);
    if (!bien) fallos++;
}
static bool escribe(const char* ruta) {
    int fd = open(ruta, O_WRONLY | O_CREAT, 0600);
    if (fd >= 0) close(fd);
    return fd >= 0;
}

static int probar(bool dispositivos) {
    char base[] = "/tmp/kintsugi_confinar_XXXXXX";
    if (!mkdtemp(base) || chdir(base) != 0) return 1;
    mkdir("dentro", 0700);
    mkdir("fuera", 0700);
    mkdir("compartida", 0700);
    mkdir("compartida/otra", 0700);
    escribe("fuera/leer.txt");
    fflush(stdout);
    pid_t hijo = fork();
    if (hijo == 0) {
        check("se aplica", kconfinar((const char*[]){ "dentro", NULL }, (const char*[]){ "falta", "compartida", NULL }, false, dispositivos));
        check("no_new_privs", prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1);
#ifdef SYS_landlock_create_ruleset
        if (syscall(SYS_landlock_create_ruleset, NULL, 0, 1) >= 1) {
            check("escribe dentro", escribe("dentro/a") && rename("dentro/a", "dentro/b") == 0 && unlink("dentro/b") == 0);
            check("escribe en una compartida", escribe("compartida/a"));
            if (syscall(SYS_landlock_create_ruleset, NULL, 0, 1) >= 2)
                check("y mueve de carpeta", rename("compartida/a", "compartida/otra/a") == 0 && unlink("compartida/otra/a") == 0);
            check("no crea fuera", !escribe("fuera/a") && errno == EACCES);
            check("no cambia fuera", !escribe("fuera/leer.txt"));
            check("no borra fuera", unlink("fuera/leer.txt") != 0);
            check("lee fuera", access("fuera/leer.txt", R_OK) == 0 && open("fuera/leer.txt", O_RDONLY) >= 0);
            check("/dev/null", escribe("/dev/null"));
            check(dispositivos ? "con dispositivos, /dev/zero" : "sin dispositivos, /dev/zero no", (open("/dev/zero", O_WRONLY) >= 0) == dispositivos);
            check("no crea en /dev", !escribe("/dev/shm/kintsugi_confinar"));
            execl("/bin/true", "true", (char*)NULL);
            check("no ejecuta programas", errno == EACCES);
        } else {
            printf("  --   este núcleo no tiene Landlock\n");
        }
#endif
        fflush(stdout);
        _exit(fallos ? 1 : 0);
    }
    int estado = 1;
    waitpid(hijo, &estado, 0);
    unlink("fuera/leer.txt");
    rmdir("compartida/otra");
    rmdir("compartida");
    rmdir("dentro");
    rmdir("fuera");
    if (chdir("/") == 0) rmdir(base);
    return WIFEXITED(estado) ? WEXITSTATUS(estado) : 1;
}

int main(void) {
    return probar(false) | probar(true);
}
