// Cómo está el equipo (demonio/sistema.h): /proc, los discos montados y los servicios.
#define _GNU_SOURCE
#include "demonio/sistema.h"
#include <ctype.h>
#include <dirent.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

static const char* const QUE[] = { "summary", "processes", "services" };

bool ksistema_vale(const char* que) {
    for (size_t i = 0; que && i < sizeof QUE / sizeof *QUE; i++)
        if (strcmp(que, QUE[i]) == 0) return true;
    return false;
}

void ksistema_texto(JsonBuf* b, const char* texto) {
    char limpio[256];
    size_t n = 0;
    for (; texto[n] && n < sizeof limpio - 1; n++)
        limpio[n] = texto[n] >= 0x20 && texto[n] < 0x7f ? texto[n] : '?';
    limpio[n] = '\0';
    json_put_string(b, limpio);
}

static void campo(JsonBuf* b, const char* nombre, const char* texto) {
    json_buf_printf(b, "\"%s\":", nombre);
    ksistema_texto(b, texto);
}

// Un archivo corto de /proc o /etc, sin el salto final. false si no se puede leer.
static bool leer(const char* raiz, const char* ruta, char* out, size_t size) {
    char donde[512];
    out[0] = '\0';
    snprintf(donde, sizeof donde, "%s%s", raiz, ruta);
    FILE* f = fopen(donde, "re");
    if (!f) return false;
    size_t n = fread(out, 1, size - 1, f);
    fclose(f);
    while (n && out[n - 1] == '\n') n--;
    out[n] = '\0';
    return true;
}

// El número de "MemTotal:   123 kB", en bytes; 0 si no está.
static unsigned long long kilos(const char* texto, const char* nombre) {
    const char* p = strstr(texto, nombre);
    return p ? strtoull(p + strlen(nombre), NULL, 10) * 1024 : 0;
}

static double encendido(const char* raiz) {
    char texto[64];
    return leer(raiz, "/proc/uptime", texto, sizeof texto) ? strtod(texto, NULL) : 0;
}

static long procesadores(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? n : 1;
}

// ============================================================================
// summary
// ============================================================================

// En /proc/mounts un espacio es "\040".
static void sin_escapes(char* t) {
    char* o = t;
    for (; *t; t++) {
        if (t[0] == '\\' && isdigit((unsigned char)t[1]) && isdigit((unsigned char)t[2]) && isdigit((unsigned char)t[3])) {
            *o++ = (char)((t[1] - '0') * 64 + (t[2] - '0') * 8 + (t[3] - '0'));
            t += 3;
        } else *o++ = *t;
    }
    *o = '\0';
}

// Solo discos de este equipo, una vez cada uno: preguntar por uno de red que no contesta no vuelve.
static void discos(const char* raiz, JsonBuf* b) {
    char donde[512], linea[2048], vistos[32][128];
    size_t n = 0;
    snprintf(donde, sizeof donde, "%s/proc/self/mounts", raiz);
    json_buf_puts(b, "[");
    FILE* f = fopen(donde, "re");
    while (f && n < 32 && fgets(linea, sizeof linea, f)) {
        char dispositivo[128], ruta[1024], tipo[32];
        if (sscanf(linea, "%127s %1023s %31s", dispositivo, ruta, tipo) != 3) continue;
        if ((strncmp(dispositivo, "/dev/", 5) != 0 && strcmp(tipo, "zfs") != 0) || strncmp(dispositivo, "/dev/loop", 9) == 0 ||
            strncmp(tipo, "fuse", 4) == 0) continue;
        bool visto = false;
        for (size_t i = 0; i < n; i++) visto = visto || strcmp(vistos[i], dispositivo) == 0;
        if (visto) continue;
        sin_escapes(ruta);
        snprintf(donde, sizeof donde, "%s%s", raiz, ruta);
        struct statvfs s;
        if (statvfs(donde, &s) != 0) continue;
        json_buf_puts(b, n ? ",{" : "{");
        campo(b, "path", ruta);
        json_buf_puts(b, ",");
        campo(b, "device", dispositivo);
        json_buf_puts(b, ",");
        campo(b, "type", tipo);
        json_buf_printf(b, ",\"size\":%llu,\"free\":%llu}", (unsigned long long)s.f_blocks * s.f_frsize,
                        (unsigned long long)s.f_bavail * s.f_frsize);
        snprintf(vistos[n++], sizeof vistos[0], "%s", dispositivo);
    }
    if (f) fclose(f);
    json_buf_puts(b, "]");
}

// "cpu  1 2 3..." o "cpu7 1 2 3...", de /proc/stat: segundos gastados y pasados desde que se encendió.
static bool gastado(const char* linea, JsonBuf* b) {
    unsigned long long v[8] = { 0 }, total = 0;   // user nice system idle iowait irq softirq steal
    if (sscanf(linea, "%*s %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) < 4) return false;
    for (int i = 0; i < 8; i++) total += v[i];
    double tic = (double)sysconf(_SC_CLK_TCK);
    json_buf_puts(b, "\"busy_s\":");
    json_put_number(b, (double)(total - v[3] - v[4]) / tic);
    json_buf_puts(b, ",\"total_s\":");
    json_put_number(b, (double)total / tic);
    return true;
}

// La frecuencia de un núcleo en MHz ("scaling_cur_freq", "cpuinfo_max_freq"), o null si el sistema no la da.
static void frecuencia(const char* raiz, int nucleo, const char* cual, JsonBuf* b) {
    char ruta[128], texto[32];
    snprintf(ruta, sizeof ruta, "/sys/devices/system/cpu/cpu%d/cpufreq/%s", nucleo, cual);
    long khz = leer(raiz, ruta, texto, sizeof texto) ? strtol(texto, NULL, 10) : 0;
    if (khz > 0) json_buf_printf(b, "%ld", khz / 1000);
    else json_buf_puts(b, "null");
}

// Todos juntos ("cpu") y uno a uno ("cores").
static void procesador(const char* raiz, JsonBuf* b) {
    char donde[512], linea[512];
    int puestos = 0, nucleo;
    snprintf(donde, sizeof donde, "%s/proc/stat", raiz);
    FILE* f = fopen(donde, "re");
    json_buf_puts(b, "\"cpu\":{");
    if (!f || !fgets(linea, sizeof linea, f) || !gastado(linea, b)) json_buf_puts(b, "\"busy_s\":0,\"total_s\":0");
    json_buf_puts(b, "},\"cores\":[");
    while (f && puestos < KSISTEMA_NUCLEOS && fgets(linea, sizeof linea, f) && sscanf(linea, "cpu%d", &nucleo) == 1) {
        json_buf_printf(b, "%s{\"id\":%d,", puestos++ ? "," : "", nucleo);
        if (!gastado(linea, b)) json_buf_puts(b, "\"busy_s\":0,\"total_s\":0");
        json_buf_puts(b, ",\"mhz\":");
        frecuencia(raiz, nucleo, "scaling_cur_freq", b);
        json_buf_puts(b, ",\"max_mhz\":");
        frecuencia(raiz, nucleo, "cpuinfo_max_freq", b);
        json_buf_puts(b, "}");
    }
    if (f) fclose(f);
    json_buf_puts(b, "]");
}

// Bytes desde que se encendió, solo de las tarjetas de verdad: un puente contaría lo mismo dos veces.
static void red(const char* raiz, JsonBuf* b) {
    char donde[512], linea[512];
    unsigned long long recibido = 0, enviado = 0;
    snprintf(donde, sizeof donde, "%s/proc/net/dev", raiz);
    FILE* f = fopen(donde, "re");
    while (f && fgets(linea, sizeof linea, f)) {
        char *p = linea + strspn(linea, " "), *dos = strrchr(p, ':');
        unsigned long long r, e;
        if (!dos || sscanf(dos + 1, "%llu %*u %*u %*u %*u %*u %*u %*u %llu", &r, &e) != 2) continue;
        *dos = '\0';
        struct stat st;
        snprintf(donde, sizeof donde, "%s/sys/class/net/%.32s/device", raiz, p);
        if (strchr(p, '/') || stat(donde, &st) != 0) continue;
        recibido += r;
        enviado += e;
    }
    if (f) fclose(f);
    json_buf_printf(b, "{\"received\":%llu,\"sent\":%llu}", recibido, enviado);
}

static void resumen(const char* raiz, JsonBuf* b) {
    char texto[8192], nombre[256] = "";
    leer(raiz, "/proc/sys/kernel/hostname", texto, sizeof texto);
    json_buf_puts(b, "{");
    campo(b, "hostname", texto);
    leer(raiz, "/etc/os-release", texto, sizeof texto);
    const char* p = strncmp(texto, "PRETTY_NAME=", 12) == 0 ? texto : strstr(texto, "\nPRETTY_NAME=");
    if (p) sscanf(strchr(p, '=') + 1, "%*[\"']%255[^\"'\n]", nombre) == 1 || sscanf(strchr(p, '=') + 1, "%255[^\n]", nombre);
    json_buf_puts(b, ",");
    campo(b, "system", nombre);
    leer(raiz, "/proc/sys/kernel/osrelease", texto, sizeof texto);
    json_buf_puts(b, ",");
    campo(b, "kernel", texto);
    double carga[3] = { 0 };
    leer(raiz, "/proc/loadavg", texto, sizeof texto);
    sscanf(texto, "%lf %lf %lf", &carga[0], &carga[1], &carga[2]);
    json_buf_printf(b, ",\"uptime_s\":%.0f,\"cpus\":%ld,\"load\":[", encendido(raiz), procesadores());
    for (int i = 0; i < 3; i++) {
        if (i) json_buf_puts(b, ",");
        json_put_number(b, carga[i]);
    }
    leer(raiz, "/proc/meminfo", texto, sizeof texto);
    json_buf_printf(b, "],\"memory\":{\"total\":%llu,\"available\":%llu},\"swap\":{\"total\":%llu,\"free\":%llu},\"disks\":",
                    kilos(texto, "MemTotal:"), kilos(texto, "MemAvailable:"), kilos(texto, "SwapTotal:"), kilos(texto, "SwapFree:"));
    discos(raiz, b);
    json_buf_puts(b, ",");
    procesador(raiz, b);
    json_buf_puts(b, ",\"network\":");
    red(raiz, b);
    json_buf_puts(b, "}");
}

// ============================================================================
// processes
// ============================================================================

typedef struct {
    int                pid;
    uid_t              uid;
    char               nombre[32];
    char               estado;
    long               hilos;
    unsigned long long memoria;   // bytes
    double             cpu;       // segundos desde que empezó
} Proceso;

static bool leer_proceso(const char* raiz, const char* pid, Proceso* p) {
    char ruta[64], texto[1024];
    struct stat st;
    snprintf(ruta, sizeof ruta, "/proc/%.16s/stat", pid);
    if (!leer(raiz, ruta, texto, sizeof texto)) return false;
    // El nombre va entre paréntesis y puede tener espacios y paréntesis.
    char *abre = strchr(texto, '('), *cierra = strrchr(texto, ')');
    if (!abre || !cierra || cierra < abre) return false;
    unsigned long long usuario = 0, sistema = 0;
    long paginas = 0;
    if (sscanf(cierra + 1, " %c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu %*s %*s %*s %*s %ld %*s %*s %*s %ld",
               &p->estado, &usuario, &sistema, &p->hilos, &paginas) != 5) return false;
    *cierra = '\0';
    snprintf(p->nombre, sizeof p->nombre, "%.31s", abre + 1);
    char donde[512];
    snprintf(donde, sizeof donde, "%s/proc/%.16s", raiz, pid);
    if (stat(donde, &st) != 0) return false;
    p->pid = atoi(pid);
    p->uid = st.st_uid;
    p->memoria = paginas > 0 ? (unsigned long long)paginas * (unsigned long long)sysconf(_SC_PAGESIZE) : 0;
    p->cpu = (double)(usuario + sistema) / (double)sysconf(_SC_CLK_TCK);
    return true;
}

static int mas_memoria(const void* a, const void* b) {
    const Proceso *x = a, *y = b;
    if (x->memoria != y->memoria) return x->memoria < y->memoria ? 1 : -1;
    return (x->pid > y->pid) - (x->pid < y->pid);
}

static const char* estado_proceso(char e) {
    switch (e) {
        case 'R': return "running";
        case 'D': return "waiting";      // el disco, casi siempre
        case 'T': case 't': return "stopped";
        case 'Z': return "zombie";
        default:  return "sleeping";
    }
}

static void usuario_de(uid_t uid, char* out, size_t size) {
    struct passwd pw, *hay = NULL;
    char sitio[4096];
    if (getpwuid_r(uid, &pw, sitio, sizeof sitio, &hay) == 0 && hay) snprintf(out, size, "%s", pw.pw_name);
    else snprintf(out, size, "%u", (unsigned)uid);
}

static bool procesos(const char* raiz, JsonBuf* b, char* err, size_t err_size) {
    char donde[512];
    snprintf(donde, sizeof donde, "%s/proc", raiz);
    DIR* d = opendir(donde);
    Proceso* todos = NULL;
    size_t n = 0, caben = 0;
    if (!d) {
        ERR("the processes cannot be read");
        return false;
    }
    for (struct dirent* e; (e = readdir(d));) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        if (n == caben) {
            size_t mas = caben ? caben * 2 : 256;
            Proceso* t = realloc(todos, mas * sizeof *t);
            if (!t) break;
            todos = t;
            caben = mas;
        }
        if (leer_proceso(raiz, e->d_name, &todos[n])) n++;   // si acaba de terminar, no sale
    }
    closedir(d);
    if (n) qsort(todos, n, sizeof *todos, mas_memoria);
    snprintf(donde, sizeof donde, "%s/proc/1/stat", raiz);
    json_buf_printf(b, "{\"total\":%zu,\"partial\":%s,\"cpus\":%ld,\"uptime_s\":", n, access(donde, R_OK) == 0 ? "false" : "true",
                    procesadores());
    json_put_number(b, encendido(raiz));
    json_buf_puts(b, ",\"items\":[");
    uid_t uid = 0;
    char usuario[64] = "";
    for (size_t i = 0; i < n && i < KSISTEMA_PROCESOS; i++) {
        const Proceso* p = &todos[i];
        if (!usuario[0] || p->uid != uid) usuario_de(uid = p->uid, usuario, sizeof usuario);
        json_buf_printf(b, "%s{\"pid\":%d,", i ? "," : "", p->pid);
        campo(b, "name", p->nombre);
        json_buf_puts(b, ",");
        campo(b, "user", usuario);
        json_buf_printf(b, ",\"state\":\"%s\",\"threads\":%ld,\"memory\":%llu,\"cpu_s\":", estado_proceso(p->estado), p->hilos, p->memoria);
        json_put_number(b, p->cpu);
        json_buf_puts(b, "}");
    }
    json_buf_puts(b, "]}");
    free(todos);
    return true;
}

// ============================================================================
// services
// ============================================================================

static bool existe(const char* raiz, const char* ruta) {
    char donde[512];
    struct stat st;
    snprintf(donde, sizeof donde, "%s%s", raiz, ruta);
    return stat(donde, &st) == 0;
}

static int un_servicio(const struct dirent* e) {
    size_t n = strlen(e->d_name);
    return e->d_name[0] != '.' && n < 128 && e->d_name[n - 1] != '~' && !strchr(e->d_name, '/');
}

// dinit solo contesta a root (su socket es 0600): salen los de /etc/dinit.d y si arrancan con el equipo.
static void dinit(const char* raiz, JsonBuf* b) {
    char donde[512], ruta[256];
    struct dirent** lista = NULL;
    snprintf(donde, sizeof donde, "%s/etc/dinit.d", raiz);
    int n = scandir(donde, &lista, un_servicio, alphasort), puestos = 0;
    for (int i = 0; i < n; i++) {
        struct stat st;
        char archivo[800];
        snprintf(archivo, sizeof archivo, "%s/%s", donde, lista[i]->d_name);
        if (puestos < KSISTEMA_SERVICIOS && stat(archivo, &st) == 0 && S_ISREG(st.st_mode)) {
            json_buf_puts(b, puestos++ ? ",{" : "{");
            campo(b, "name", lista[i]->d_name);
            snprintf(ruta, sizeof ruta, "/etc/dinit.d/boot.d/%.128s", lista[i]->d_name);
            json_buf_printf(b, ",\"description\":\"\",\"state\":null,\"enabled\":%s}", existe(raiz, ruta) ? "true" : "false");
        }
        free(lista[i]);
    }
    free(lista);
}

static bool servicios(const char* raiz, JsonBuf* b, char* err, size_t err_size) {
    if (existe(raiz, "/run/dinitctl")) {
        json_buf_puts(b, "{\"manager\":\"dinit\",\"partial\":true,\"items\":[");
        dinit(raiz, b);
    } else if (existe(raiz, "/run/systemd/system")) {
        bool faltan = false;
        JsonBuf items;
        json_buf_init(&items);
        if (!ksistema_systemd(&items, &faltan, err, err_size)) {
            json_buf_free(&items);
            return false;
        }
        json_buf_printf(b, "{\"manager\":\"systemd\",\"partial\":%s,\"items\":[", faltan ? "true" : "false");
        if (items.len) json_buf_put(b, items.data, items.len);
        json_buf_free(&items);
    } else json_buf_puts(b, "{\"manager\":\"\",\"partial\":false,\"items\":[");
    json_buf_puts(b, "]}");
    return true;
}

bool ksistema_json(const char* que, const char* raiz, JsonBuf* b, char* err, size_t err_size) {
    if (!ksistema_vale(que)) {
        ERR("daemon.system gives \"summary\", \"processes\" or \"services\"");
        return false;
    }
    if (strcmp(que, "processes") == 0) return procesos(raiz, b, err, err_size);
    if (strcmp(que, "services") == 0) return servicios(raiz, b, err, err_size);
    resumen(raiz, b);
    return true;
}
