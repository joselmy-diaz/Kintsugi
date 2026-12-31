// Cliente del socket del demonio: una respuesta que llega tarde no es la de la
// petición siguiente (kcliente_pedir).
#define _GNU_SOURCE   // mkdtemp
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "demonio/cliente.h"
#include "utils/json.h"

static int g_listen;

static void answer(int fd, const char* line, int wait_ms) {
    usleep((useconds_t)wait_ms * 1000);
    char out[64];
    int n = snprintf(out, sizeof out, "{\"ok\":true,\"for\":\"%s\"}\n", line);
    assert(write(fd, out, (size_t)n) == n);
}

// Contesta en orden; a "slowN", 300 ms después.
static void* server(void* arg) {
    (void)arg;
    int fd = accept(g_listen, NULL, NULL);
    FILE* in = fdopen(fd, "r");
    char line[64];
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\n")] = '\0';
        answer(fd, line, strncmp(line, "slow", 4) == 0 ? 300 : 0);
    }
    fclose(in);
    return NULL;
}

static bool ask(KConexion* c, const char* line, int timeout_ms, KCliError* why) {
    char err[128];
    KValue r = kcliente_pedir(c, line, timeout_ms, why, err, sizeof err);
    if (kv_is_null(r)) return false;
    const char* whose = json_get_string(r, "for");
    if (!whose || strcmp(whose, line) != 0) {
        fprintf(stderr, "asked %s and got the answer to %s\n", line, whose ? whose : "?");
        assert(!"the answer to another request");
    }
    dc_release(r);
    return true;
}

int main(void) {
    char dir[] = "/tmp/kintsugi-client.XXXXXX";
    assert(mkdtemp(dir));
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s/s", dir);
    g_listen = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(bind(g_listen, (struct sockaddr*)&a, sizeof a) == 0 && listen(g_listen, 1) == 0);
    pthread_t t;
    pthread_create(&t, NULL, server, NULL);

    KCliError why;
    KConexion* c = kcliente_conectar(a.sun_path, 2000, &why, NULL, 0);
    assert(c);
    assert(ask(c, "one", 2000, &why));
    // Una que no llega a tiempo, y la siguiente.
    assert(!ask(c, "slow1", 50, &why) && why == KCLI_TIEMPO);
    assert(ask(c, "two", 5000, &why));
    assert(ask(c, "three", 5000, &why));
    // Dos seguidas sin contestar.
    assert(!ask(c, "slow2", 50, &why) && why == KCLI_TIEMPO);
    assert(!ask(c, "slow3", 50, &why) && why == KCLI_TIEMPO);
    assert(ask(c, "four", 5000, &why));
    // Ya llegó antes de pedir la siguiente.
    assert(!ask(c, "slow4", 50, &why));
    usleep(500000);
    assert(ask(c, "five", 2000, &why));
    kcliente_cerrar(c);
    pthread_join(t, NULL);
    close(g_listen);
    unlink(a.sun_path);
    rmdir(dir);
    puts("test_client: OK");
    return 0;
}
