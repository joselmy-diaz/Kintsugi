// kintsugid: el demonio de Kintsugi, un ejecutable aparte de la VM y del
// cliente. Diseño: docs/implementation/vm-demonio.md
#include "interno.h"
#include "demonio/pasarela.h"
#include "logging.h"
#include "jit/jit.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void ayuda(FILE* f) {
    fprintf(f,
            "Usage: kintsugid [options]\n"
            "\n"
            "Runs the installed scripts in the background and answers kintsugictl\n"
            "through its socket. The system starts it as a service (dinit or systemd).\n"
            "\n"
            "Options:\n"
            "  --user NAME                 start as root and drop to this user (kintsugi)\n"
            "  --data DIR                  keep everything in DIR, without root (tests)\n"
            "  --gateway-user NAME|UID     accept remote connections (remote TOKEN) only from this\n"
            "                              user: the one kintsugi-gateway runs as. Without it,\n"
            "                              the one in /etc/kintsugi/gateway.conf (with --data,\n"
            "                              DIR/gateway.conf)\n"
            "  --test-permissions yes|no|requests|once\n"
            "                              answer authorizations without polkit (only with --data;\n"
            "                              requests: yes to `request`, no to everything else)\n"
            "  -h, --help                  show this help\n"
            "\n"
            "Design and usage: docs/implementation/vm-demonio.md\n");
}

int main(int argc, char* argv[]) {
    log_init();
    // Sin JIT en el demonio hasta decidirlo (docs/implementation/jit.md):
    // el código generado amplía la superficie de un servicio con root cerca.
    vm_jit_set_mode(JIT_MODE_OFF);
    KDemonioOpciones op = {0};
    op.pasarela_uid = -1;
    krutas_sistema(&op.rutas);
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        const char* valor = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            ayuda(stdout);
            return 0;
        }
        if (!strcmp(a, "--user") && valor) {
            op.usuario = valor;
            i++;
        } else if (!strcmp(a, "--data") && valor) {
            char real[PATH_MAX];
            if (!realpath(valor, real)) snprintf(real, sizeof real, "%s", valor);
            if (!krutas_datos(&op.rutas, real)) {
                fprintf(stderr, "kintsugid: the --data path is too long\n");
                return 2;
            }
            i++;
        } else if (!strcmp(a, "--gateway-user") && valor) {
            long uid = kpasarela_uid(valor);
            if (uid < 0) {
                fprintf(stderr, "kintsugid: --gateway-user: unknown user (and not root): %s\n", valor);
                return 2;
            }
            op.pasarela_uid = uid;
            i++;
        } else if (!strcmp(a, "--test-permissions") && valor &&
                   (!strcmp(valor, "yes") || !strcmp(valor, "no") ||
                    !strcmp(valor, "requests") || !strcmp(valor, "once"))) {
            op.permisos_prueba = valor;
            i++;
        } else {
            fprintf(stderr, "kintsugid: invalid option: %s\n\n", a);
            ayuda(stderr);
            return 2;
        }
    }
    return kdemonio_main(&op);
}
