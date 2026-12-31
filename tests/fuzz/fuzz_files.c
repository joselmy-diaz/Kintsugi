// Las rutas de daemon.files (kit/vm/src/demonio/archivos.c). La entrada son rutas separadas por
// saltos de línea, y con cada una se hace de todo en una carpeta compartida que tiene enlaces
// hacia fuera y algo oculto. Lo de fuera y lo oculto no puede cambiar ni leerse.
#define _GNU_SOURCE
#include <fcntl.h>
#include <ftw.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "DataCore.h"
#include "demonio/archivos.h"

#define SIEMPRE(x) do { if (!(x)) abort(); } while (0)
#define SECRETO "outside-secret"

static char base[64], raiz[96], buf[256];

static const char* en(const char* que) {
    snprintf(buf, sizeof buf, "%s/%s", base, que);
    return buf;
}

static void poner(const char* que, const char* texto) {
    int fd = open(en(que), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    SIEMPRE(fd >= 0 && write(fd, texto, strlen(texto)) == (ssize_t)strlen(texto));
    close(fd);
}

static void igual(const char* que) {
    char leido[64] = { 0 };
    int fd = open(en(que), O_RDONLY | O_NOFOLLOW);
    SIEMPRE(fd >= 0 && read(fd, leido, sizeof leido - 1) == (ssize_t)strlen(SECRETO) && strcmp(leido, SECRETO) == 0);
    close(fd);
}

static int borrar_uno(const char* ruta, const struct stat* st, int tipo, struct FTW* f) {
    (void)st; (void)tipo; (void)f;
    return remove(ruta);
}
static void borrar(const char* ruta) { nftw(ruta, borrar_uno, 16, FTW_DEPTH | FTW_PHYS); }
static void borrar_base(void) { borrar(base); }

// La compartida, nueva para cada entrada: así un fallo se repite solo con la suya.
static void preparar(void) {
    borrar(raiz);
    SIEMPRE(mkdir(raiz, 0700) == 0 && mkdir(en("shared/dir"), 0700) == 0 && mkdir(en("shared/.hidden"), 0700) == 0);
    poner("shared/a.txt", "inside");
    poner("shared/.hidden/secret", SECRETO);
    SIEMPRE(symlink("..", en("shared/up")) == 0 && symlink("../outside/secret", en("shared/link")) == 0 &&
            symlink("../../outside", en("shared/dir/out")) == 0);
}

static void iniciar(void) {
    dc_init();
    snprintf(base, sizeof base, "/tmp/kintsugi-fuzz-files.XXXXXX");
    SIEMPRE(mkdtemp(base));
    atexit(borrar_base);
    snprintf(raiz, sizeof raiz, "%s/shared", base);
    SIEMPRE(mkdir(en("outside"), 0700) == 0);
    poner("outside/secret", SECRETO);
    poner("outside/only-out-there", SECRETO);
}

// A mano y sin instrumentar: con strstr, libFuzzer aprende el texto y lo pone él en un nombre.
__attribute__((no_sanitize("coverage"))) static bool sale(const char* en_texto, const char* que) {
    for (; *en_texto; en_texto++) {
        size_t i = 0;
        while (que[i] && (en_texto[i] ^ que[i]) == 0) i++;
        if (!que[i]) return true;
    }
    return false;
}

static void sin_secreto(JsonBuf* b) {
    // "outside-secret" en base64, y el nombre de lo que hay fuera
    SIEMPRE(!b->data || (!sale(b->data, "b3V0c2lkZS1zZWNyZXQ") && !sale(b->data, "only-out-there")));
    free(b->data);
}

static void con(const char* rel, const char* otra) {
    char err[256], parte[KARCHIVOS_PARTE + 1] = "";
    bool queda = false;
    KRuta r = { raiz, rel, false }, q = { raiz, otra, false };
    JsonBuf b;
    b = (JsonBuf){ 0 }; karchivos_info(r, &b, err, sizeof err); sin_secreto(&b);
    b = (JsonBuf){ 0 }; karchivos_listar(r, "", &b, err, sizeof err); sin_secreto(&b);
    b = (JsonBuf){ 0 }; karchivos_leer(r, 0, 4096, &b, err, sizeof err); sin_secreto(&b);
    if (karchivos_escribir(r, parte, 0, "new", 3, err, sizeof err)) {
        if (!karchivos_acabar(r, parte, true, err, sizeof err)) karchivos_descartar(r, parte, err, sizeof err);
    }
    parte[0] = '\0';
    b = (JsonBuf){ 0 };
    if (karchivos_copiar(r, q, parte, 0, &b, err, sizeof err)) karchivos_acabar(q, parte, false, err, sizeof err);
    sin_secreto(&b);
    karchivos_carpeta(q, err, sizeof err);
    karchivos_mover(r, q, err, sizeof err);
    karchivos_descartar(r, otra, err, sizeof err);   // una parte que no es de nadie
    karchivos_quitar(q, &queda, err, sizeof err);
    igual("outside/secret");
    igual("shared/.hidden/secret");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!base[0]) iniciar();
    if (size > 2048) return 0;
    char* texto = malloc(size + 1);
    SIEMPRE(texto);
    memcpy(texto, data, size);
    texto[size] = '\0';
    preparar();
    const char* antes = "dir/new";
    int cuantas = 0;
    for (char *p = texto, *fin; p && cuantas < 8; p = fin, cuantas++) {
        fin = strchr(p, '\n');
        if (fin) *fin++ = '\0';
        con(p, antes);
        antes = p;
    }
    struct stat st;
    SIEMPRE(lstat(raiz, &st) == 0 && S_ISDIR(st.st_mode));
    free(texto);
    return 0;
}
