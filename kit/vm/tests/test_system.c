// Cómo está el equipo (src/demonio/sistema.c), con un sistema de mentira en una carpeta. Con
// "systemd" como argumento, dice los servicios del bus que haya (tests/demonio/checks/system.py).
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "DataCore.h"
#include "demonio/sistema.h"

static int fails = 0;
static char root[] = "/tmp/kintsugi-test-system.XXXXXX";

static void check(const char* what, bool ok) {
    if (ok) return;
    printf("FAIL %s\n", what);
    fails++;
}

static void put(const char* path, const char* text) {
    char full[512];
    snprintf(full, sizeof full, "%s%s", root, path);
    for (char* p = full + strlen(root) + 1; (p = strchr(p, '/')); p++) {
        *p = '\0';
        mkdir(full, 0755);
        *p = '/';
    }
    FILE* f = fopen(full, "w");
    if (!f) abort();
    fputs(text, f);
    fclose(f);
}

static void take(const char* path) {
    char full[512];
    snprintf(full, sizeof full, "%s%s", root, path);
    unlink(full);
}

// Lo que da, como texto; y tiene que ser JSON.
static char* ask(const char* what) {
    JsonBuf b;
    char err[256] = "";
    json_buf_init(&b);
    if (!ksistema_json(what, root, &b, err, sizeof err)) {
        printf("FAIL %s: %s\n", what, err);
        fails++;
        json_buf_free(&b);
        return strdup("");
    }
    KValue v = KV_NULL;
    check("it is JSON", json_parse(b.data, b.len, &v, err, sizeof err));
    dc_release(v);
    return json_buf_take(&b);
}

static bool has(const char* what, const char* const* parts) {
    char* text = ask(what);
    bool ok = true;
    for (; *parts; parts++)
        if (!strstr(text, *parts)) {
            printf("FAIL %s without %s\n  %s\n", what, *parts, text);
            ok = false;
            fails++;
        }
    free(text);
    return ok;
}

#define STAT(pid, name, state, user, system, threads, pages) \
    pid " (" name ") " state " 1 1 1 0 -1 0 0 0 0 0 " user " " system " 0 0 20 0 " threads " 0 100 4096 " pages " 0 0\n"

int main(int argc, char** argv) {
    dc_init();
    char err[256] = "";
    if (argc > 1 && strcmp(argv[1], "systemd") == 0) {
        JsonBuf b;
        bool more = false;
        json_buf_init(&b);
        bool ok = ksistema_systemd(&b, &more, err, sizeof err);
        printf("%s\n", ok ? (b.data ? b.data : "") : err);
        json_buf_free(&b);
        return ok ? 0 : 1;
    }
    if (!mkdtemp(root)) return 1;
    put("/proc/sys/kernel/hostname", "box\"one\n");
    put("/proc/sys/kernel/osrelease", "6.1\n");
    put("/etc/os-release", "NAME=x\nPRETTY_NAME=\"Some Linux\"\n");
    put("/proc/uptime", "3600.55 100.0\n");
    put("/proc/loadavg", "0.50 1.25 2.00 1/200 999\n");
    put("/proc/meminfo", "MemTotal:  1000 kB\nMemFree: 1 kB\nMemAvailable:   250 kB\nSwapTotal: 8 kB\nSwapFree: 4 kB\n");
    put("/data disk/x", "");
    put("/net/x", "");
    put("/proc/self/mounts", "proc /proc proc rw 0 0\n/dev/sda1 /data\\040disk ext4 rw 0 0\n/dev/sda1 /net ext4 rw 0 0\n"
                             "server:/x /net nfs rw 0 0\n/dev/loop1 /net squashfs ro 0 0\n/dev/sdb /gone ext4 rw 0 0\n");
    put("/proc/stat", "cpu  100 0 50 800 50 0 0 0 0 0\ncpu0 100 0 0 100\ncpu1 0 0 0 200\nintr 1 2 3 4\n");
    put("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "2400123\n");
    put("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", "4000000\n");
    put("/sys/class/net/eth0/device/x", "");
    put("/proc/net/dev", "Inter-| Receive\n face |bytes\n    lo: 999 1 0 0 0 0 0 0 999 1 0 0 0 0 0 0\n"
                         "  eth0: 1000 1 0 0 0 0 0 0 20 1 0 0 0 0 0 0\n virbr0: 7 1 0 0 0 0 0 0 7 1 0 0 0 0 0 0\n");
    const char* summary[] = { "\"cpu\":{\"busy_s\":1.5,\"total_s\":10}", "\"cores\":[{\"id\":0,\"busy_s\":1,\"total_s\":2,\"mhz\":2400,\"max_mhz\":4000},"
                              "{\"id\":1,\"busy_s\":0,\"total_s\":2,\"mhz\":null,\"max_mhz\":null}]", "\"network\":{\"received\":1000,\"sent\":20}",
                              "\"hostname\":\"box\\\"one\"", "\"system\":\"Some Linux\"", "\"kernel\":\"6.1\"", "\"load\":[0.5,1.25,2]",
                              "\"memory\":{\"total\":1024000,\"available\":256000}", "\"swap\":{\"total\":8192,\"free\":4096}",
                              "\"disks\":[{\"path\":\"/data disk\",\"device\":\"/dev/sda1\",\"type\":\"ext4\",\"size\":", NULL };
    has("summary", summary);
    char* text = ask("summary");
    check("only this computer's disks, once each", !strstr(text, "/net") && !strstr(text, "nfs") && !strstr(text, "/gone"));
    free(text);

    put("/proc/1/stat", STAT("1", "init", "S", "100", "100", "1", "10"));
    put("/proc/20/stat", STAT("20", "a (b) \xff\n", "R", "0", "50", "4", "1000"));
    put("/proc/20/cmdline", "a --password=hunter2");
    put("/proc/21/stat", "21 (broken");
    put("/proc/22/other", "");
    const char* processes[] = { "\"total\":2", "\"partial\":false", "{\"pid\":20,\"name\":\"a (b) ??\"", "\"state\":\"running\",\"threads\":4,",
                                "\"cpu_s\":2}", NULL };
    has("processes", processes);
    text = ask("processes");
    check("the one with more memory first", strstr(text, "\"pid\":20") < strstr(text, "\"pid\":1,"));
    check("never the command line", !strstr(text, "hunter2"));
    free(text);
    take("/proc/1/stat");
    const char* hidden[] = { "\"partial\":true", NULL };
    has("processes", hidden);
    for (int i = 100; i < 100 + KSISTEMA_PROCESOS + 50; i++) {
        char path[64], line[256];
        snprintf(path, sizeof path, "/proc/%d/stat", i);
        snprintf(line, sizeof line, "%d (\"\"\"\"\"\"\"\"\"\"\"\"\"\"\") S 1 1 1 0 -1 0 0 0 0 0 9999999 9999999 0 0 20 0 9999 0 100 4096 99999999 0 0\n", i);
        put(path, line);
    }
    text = ask("processes");
    check("the biggest list fits in a message", strlen(text) < 60000 && strstr(text, "\"total\":351"));
    free(text);

    const char* none[] = { "{\"manager\":\"\",\"partial\":false,\"items\":[]}", NULL };
    has("services", none);
    put("/run/dinitctl", "");
    put("/etc/dinit.d/sshd", "type = process\n");
    put("/etc/dinit.d/web", "type = process\n");
    put("/etc/dinit.d/web~", "");
    put("/etc/dinit.d/.old", "");
    put("/etc/dinit.d/boot.d/web", "");
    const char* dinit[] = { "{\"manager\":\"dinit\",\"partial\":true,\"items\":[{\"name\":\"sshd\",\"description\":\"\",\"state\":null,\"enabled\":false},"
                            "{\"name\":\"web\",\"description\":\"\",\"state\":null,\"enabled\":true}]}", NULL };
    has("services", dinit);

    JsonBuf b;
    json_buf_init(&b);
    check("nothing else", !ksistema_json("shadow", root, &b, err, sizeof err) && strstr(err, "summary") && b.len == 0);
    json_buf_free(&b);
    char order[64];
    snprintf(order, sizeof order, "rm -r '%s'", root);
    if (system(order) != 0) fails++;
    if (fails == 0) printf("OK\n");
    return fails ? 1 : 0;
}
