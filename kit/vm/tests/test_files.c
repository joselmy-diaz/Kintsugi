// Los archivos de una carpeta compartida (demonio/archivos.h): que no se salga de ella.
#define _GNU_SOURCE
#include "demonio/archivos.h"
#include "utils/base64.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static int fails = 0;
static char err[320], top[64], root[96];

static void check(const char* what, bool ok) {
    if (ok) return;
    printf("FAIL %s (err: \"%s\")\n", what, err);
    fails++;
}
static KRuta at(const char* rel) { return (KRuta){ root, rel, false }; }
static const char* path(const char* rel) {
    static char out[4][PATH_MAX];
    static int i;
    char* p = out[i++ % 4];
    snprintf(p, PATH_MAX, "%s/%s", top, rel);
    return p;
}
static void put(const char* rel, const char* text) {
    FILE* f = fopen(path(rel), "w");
    if (!f || fputs(text, f) < 0 || fclose(f) != 0) abort();
}
static bool holds(const char* rel, const char* text) {
    char b[256] = "";
    FILE* f = fopen(path(rel), "r");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    return n == strlen(text) && !memcmp(b, text, n);
}
// El JSON que contesta, o NULL. Vale hasta la siguiente.
static const char* got(bool ok, JsonBuf* b) {
    static char* last;
    free(last);
    last = json_buf_take(b);
    return ok ? last : NULL;
}
static const char* info(const char* rel) { JsonBuf b; json_buf_init(&b); bool ok = karchivos_info(at(rel), &b, err, sizeof err); return got(ok, &b); }
static const char* list(const char* rel, const char* after) { JsonBuf b; json_buf_init(&b); bool ok = karchivos_listar(at(rel), after, &b, err, sizeof err); return got(ok, &b); }
static const char* read_at(const char* rel, int64_t from, size_t n) { JsonBuf b; json_buf_init(&b); bool ok = karchivos_leer(at(rel), from, n, &b, err, sizeof err); return got(ok, &b); }
static bool has(const char* text, const char* what) { return text && strstr(text, what); }

static bool write_all(const char* rel, const char* text, bool replace) {
    char part[KARCHIVOS_PARTE + 1] = "";
    return karchivos_escribir(at(rel), part, 0, text, strlen(text), err, sizeof err) &&
           karchivos_acabar(at(rel), part, replace, err, sizeof err);
}

static void looking(void) {
    check("info", has(info("a.txt"), "\"name\":\"a.txt\",\"dir\":false,\"link\":false,\"size\":3"));
    check("the root", has(info(""), "\"name\":\"shared\",\"dir\":true"));
    check("a link is a link", has(info("out"), "\"link\":true"));
    check("list", has(list("", ""), "\"total\":7") && has(list("", ""), "\"next\":null"));
    check("hidden and bad names do not show", !has(list("", ""), ".secret") && !has(list("", ""), "bad"));
    check("after a name", has(list("", "fifo"), "in-link") && !has(list("", "fifo"), "a.txt"));
    check("read", has(read_at("a.txt", 0, 10), "\"data\":\"b25l\",\"size\":3") && has(read_at("a.txt", 0, 10), "\"end\":true"));
    check("read a piece", has(read_at("a.txt", 1, 1), "\"data\":\"bg==\"") && has(read_at("a.txt", 1, 1), "\"end\":false"));
    check("read past the end", has(read_at("a.txt", 50, 1), "\"data\":\"\"") && has(read_at("a.txt", 50, 1), "\"end\":true"));
    check("too much", !read_at("a.txt", 0, KARCHIVOS_TROZO + 1) && !read_at("a.txt", 0, 0) && !read_at("a.txt", -1, 1));
    check("a folder is not a file", !read_at("dir", 0, 1));
    check("a pipe does not wait", !read_at("fifo", 0, 1) && has(err, "not a file"));
}

static void outside(void) {
    static const char* const BAD[] = { "..", "../private/mine", "dir/../../private/mine", "/etc/passwd", "dir//in", "dir/", ".", "./a.txt",
                                       "out/mine", "out-file", "in-link", "dir/up/private/mine", ".secret", ".secret/key",
                                       ".kintsugi-part-0123456789abcdef" };
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        char what[128];
        snprintf(what, sizeof what, "outside: %s", BAD[i]);
        bool gone, link = !strcmp(BAD[i], "out-file") || !strcmp(BAD[i], "in-link");
        check(what, !read_at(BAD[i], 0, 1) && !list(BAD[i], ""));
        if (link) continue;   // el enlace mismo está en la carpeta: se puede quitar
        char part[KARCHIVOS_PARTE + 1] = "";
        check(what, !karchivos_escribir(at(BAD[i]), part, 0, "x", 1, err, sizeof err) && !karchivos_carpeta(at(BAD[i]), err, sizeof err));
        check(what, !karchivos_quitar(at(BAD[i]), &gone, err, sizeof err));
        check(what, !karchivos_mover(at(BAD[i]), at("moved"), err, sizeof err) && !karchivos_mover(at("a.txt"), at(BAD[i]), err, sizeof err));
    }
    check("nothing outside changed", holds("private/mine", "mine") && holds("shared/a.txt", "one") && holds("shared/.secret/key", "key"));
    char real[96];
    snprintf(real, sizeof real, "%s", root);
    snprintf(root, sizeof root, "%s/linked", top);
    check("a shared folder that became a link", !info(""));
    snprintf(root, sizeof root, "%s", real);
    bool gone;
    check("the root is not removed", !karchivos_quitar(at(""), &gone, err, sizeof err) && !karchivos_mover(at(""), at("dir/x"), err, sizeof err));
}

static void changing(void) {
    char part[KARCHIVOS_PARTE + 1] = "";
    check("begin", karchivos_escribir(at("new"), part, 0, "ab", 2, err, sizeof err));
    check("not there yet", !info("new") && !has(list("", ""), "part"));
    check("a gap", !karchivos_escribir(at("new"), part, 5, "x", 1, err, sizeof err));
    check("again the same", !karchivos_escribir(at("new"), part, 0, "x", 1, err, sizeof err));
    check("continue", karchivos_escribir(at("new"), part, 2, "cd", 2, err, sizeof err));
    check("finish", karchivos_acabar(at("new"), part, false, err, sizeof err) && holds("shared/new", "abcd"));
    check("finish twice", !karchivos_acabar(at("new"), part, false, err, sizeof err));
    check("does not replace", !write_all("new", "zz", false) && holds("shared/new", "abcd"));
    check("replaces if asked", write_all("new", "zz", true) && holds("shared/new", "zz"));
    check("a write through a link replaces the link", write_all("out-file", "zz", true) && holds("private/mine", "mine") && holds("shared/out-file", "zz"));
    part[0] = '\0';
    check("discard", karchivos_escribir(at("gone"), part, 0, "ab", 2, err, sizeof err) && karchivos_descartar(at("gone"), part, err, sizeof err) &&
                     !karchivos_acabar(at("gone"), part, false, err, sizeof err));
    // Copiar sin sacarlo, y con una parte elegida por quien copia.
    char mine[KARCHIVOS_PARTE + 1] = "00000000000000bb";
    JsonBuf b;
    json_buf_init(&b);
    bool copied = karchivos_copiar(at("a.txt"), at("dir/copy"), mine, 0, &b, err, sizeof err);
    check("copy", has(got(copied, &b), "\"part\":\"00000000000000bb\",\"at\":3,\"size\":3") &&
                  karchivos_acabar(at("dir/copy"), mine, false, err, sizeof err) && holds("shared/dir/copy", "one"));
    json_buf_init(&b);
    copied = karchivos_copiar(at("out-file2"), at("dir/copy2"), mine, 0, &b, err, sizeof err) ||
             karchivos_copiar(at("out/mine"), at("dir/copy2"), mine, 0, &b, err, sizeof err) ||
             karchivos_copiar(at("a.txt"), at("out/copy2"), mine, 0, &b, err, sizeof err) ||
             karchivos_copiar(at("fifo"), at("dir/copy2"), mine, 0, &b, err, sizeof err);
    check("copy does not get out", !copied && !got(false, &b));
    // Un enlace puesto con el nombre de la parte: no se escribe en lo de fuera.
    char trick[KARCHIVOS_PARTE + 1] = "00000000000000aa";
    if (link(path("private/mine"), path("shared/.kintsugi-part-00000000000000aa")) != 0) abort();
    check("a hard link as a part", !karchivos_escribir(at("t"), trick, 4, "x", 1, err, sizeof err) && holds("private/mine", "mine"));
    unlink(path("shared/.kintsugi-part-00000000000000aa"));
    check("a part that is not one", !karchivos_acabar(at("t"), "../../private/mi", false, err, sizeof err));
    check("make a folder", karchivos_carpeta(at("dir/more"), err, sizeof err) && !karchivos_carpeta(at("dir/more"), err, sizeof err));
    check("move", karchivos_mover(at("new"), at("dir/more/new"), err, sizeof err) && holds("shared/dir/more/new", "zz"));
    check("move does not replace", !karchivos_mover(at("a.txt"), at("dir/more/new"), err, sizeof err) && holds("shared/a.txt", "one"));
    check("into itself", !karchivos_mover(at("dir"), at("dir/more/dir"), err, sizeof err));
    for (int i = 0; i < 2500; i++) {
        char rel[64];
        snprintf(rel, sizeof rel, "shared/dir/more/f%d", i);
        put(rel, "");
    }
    if (symlink(path("private"), path("shared/dir/more/away")) != 0) abort();
    const char* page = list("dir/more", "");
    check("pages", has(page, "\"total\":2502") && !has(page, "\"next\":null") && strlen(page) < 60000);
    bool more = true;
    int calls = 0;
    while (more && calls < 10 && karchivos_quitar(at("dir/more"), &more, err, sizeof err)) calls++;
    check("remove a big folder, in calls", !more && calls == 2 && !info("dir/more") && holds("private/mine", "mine"));
}

// Alguien cambia una carpeta por un enlace a lo de fuera mientras se lee y se escribe dentro.
static atomic_bool stop;
static void* swapper(void* unused) {
    (void)unused;
    char a[PATH_MAX], b[PATH_MAX];
    snprintf(a, sizeof a, "%s", path("shared/race"));
    snprintf(b, sizeof b, "%s", path("shared/trap"));
    while (!atomic_load(&stop)) syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 2u /* RENAME_EXCHANGE */);
    return NULL;
}
static void race(void) {
    if (mkdir(path("shared/race"), 0755) || symlink(path("private"), path("shared/trap"))) abort();
    put("shared/race/mine", "good");
    pthread_t t;
    if (pthread_create(&t, NULL, swapper, NULL)) abort();
    int leaked = 0, ok = 0;
    for (int i = 0; i < 20000; i++) {
        const char* r = read_at("race/mine", 0, 10);
        if (r && !has(r, "Z29vZA==")) leaked++;
        ok += r != NULL;
        if (i % 20 == 0) write_all("race/planted", "x", true);
    }
    atomic_store(&stop, true);
    pthread_join(t, NULL);
    check("a race never gets out", leaked == 0 && access(path("private/planted"), F_OK) != 0 && holds("private/mine", "mine"));
    check("and sometimes it reads", ok > 0);
}

int main(void) {
    snprintf(top, sizeof top, "/tmp/kintsugi-files.XXXXXX");
    if (!mkdtemp(top)) return 1;
    snprintf(root, sizeof root, "%s/shared", top);
    if (mkdir(root, 0755) || mkdir(path("private"), 0755) || mkdir(path("shared/dir"), 0755) || mkdir(path("shared/.secret"), 0755)) return 1;
    put("private/mine", "mine");
    put("shared/a.txt", "one");
    put("shared/.secret/key", "key");
    put("shared/bad\xff", "x");
    put("shared/ñandú", "x");
    if (symlink(path("private"), path("shared/out")) || symlink(path("private/mine"), path("shared/out-file")) ||
        symlink("a.txt", path("shared/in-link")) || symlink("../..", path("shared/dir/up")) || symlink("shared", path("linked")) ||
        mkfifo(path("shared/fifo"), 0644)) return 1;
    looking();
    outside();
    changing();
    race();
    char command[128];
    snprintf(command, sizeof command, "rm -rf -- '%s'", top);
    if (system(command) != 0) fails++;
    printf(fails ? "%d failed\n" : "files: ok\n", fails);
    return fails != 0;
}
