// Buscar equipos en la red: ver buscar.h.
#define _GNU_SOURCE
#include "buscar.h"
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define GRUPO "224.0.0.251"
#define PUERTO 5353
#define SERVICIO "_kintsugi._tcp.local"
#define REDES_MAX 16
#define TIPO_PTR 12
#define TIPO_TXT 16
#define TIPO_SRV 33

// Cabecera, el nombre, PTR e IN. Desde un puerto que no es el 5353: la respuesta viene
// directa aquí (RFC 6762, 6.7), y no hay que compartir el 5353 con avahi.
static const uint8_t PREGUNTA[] = "\0\0\0\0\0\1\0\0\0\0\0\0\x09_kintsugi\4_tcp\5local\0\0\x0c\0\1";

// Lee un nombre en `pos` y deja en out sus partes unidas con puntos, en minúsculas las
// letras. El sitio que sigue, o 0 si está mal. Cada salto va hacia atrás: no hay vueltas.
static size_t nombre(const uint8_t* d, size_t len, size_t pos, char* out, size_t size) {
    size_t sigue = 0, n = 0, tope = pos;
    out[0] = '\0';
    while (pos < len) {
        uint8_t k = d[pos];
        if (k == 0) return sigue ? sigue : pos + 1;
        if ((k & 0xc0) == 0xc0) {
            if (pos + 1 >= len) return 0;
            size_t a = (size_t)(k & 0x3f) << 8 | d[pos + 1];
            if (a >= tope) return 0;
            if (!sigue) sigue = pos + 2;
            pos = tope = a;
            continue;
        }
        if (k & 0xc0 || pos + 1 + k > len || n + k + 2 > size) return 0;
        if (n) out[n++] = '.';
        for (size_t i = 0; i < k; i++) {
            char c = (char)d[pos + 1 + i];
            if (c == '\0') return 0;
            out[n++] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
        }
        out[n] = '\0';
        pos += 1u + k;
    }
    return 0;
}

static unsigned dos(const uint8_t* p) { return (unsigned)p[0] << 8 | p[1]; }

static bool simple(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || strchr("-_.", s[i]))) return false;
    return n > 0;
}

static void leer_txt(const uint8_t* d, size_t len, KCercano* out) {
    for (size_t i = 0; i < len && i + 1 + d[i] <= len; i += 1u + d[i]) {
        const char* t = (const char*)d + i + 1;
        size_t n = d[i];
        if (n == 10 && memcmp(t, "requests=1", 10) == 0) out->pide = true;
        if (n == 19 && memcmp(t, "id=", 3) == 0 && simple(t + 3, 16)) memcpy(out->id, t + 3, 16);
    }
}

bool kbuscar_leer(const uint8_t* d, size_t len, const char* ip, KCercano* out) {
    memset(out, 0, sizeof *out);
    if (len < 12 || !(d[2] & 0x80)) return false;
    char quien[256], suyo[256] = "", que[256];
    size_t pos = 12;
    for (unsigned i = dos(d + 4); i > 0; i--) {
        pos = nombre(d, len, pos, quien, sizeof quien);
        if (!pos || pos + 4 > len) return false;
        pos += 4;
    }
    for (unsigned i = dos(d + 6) + dos(d + 8) + dos(d + 10); i > 0; i--) {
        pos = nombre(d, len, pos, quien, sizeof quien);
        if (!pos || pos + 10 > len) return false;
        unsigned tipo = dos(d + pos), largo = dos(d + pos + 8);
        pos += 10;
        if (pos + largo > len) return false;
        if (tipo == TIPO_PTR && strcmp(quien, SERVICIO) == 0 && !suyo[0]) {
            if (!nombre(d, len, pos, suyo, sizeof suyo)) return false;
        } else if (tipo == TIPO_SRV && suyo[0] && strcmp(quien, suyo) == 0 && largo > 6) {
            out->puerto = (uint16_t)dos(d + pos + 4);
            if (!nombre(d, len, pos + 6, que, sizeof que)) return false;
        } else if (tipo == TIPO_TXT && suyo[0] && strcmp(quien, suyo) == 0) {
            leer_txt(d + pos, largo, out);
        }
        pos += largo;
    }
    // "EQUIPO._kintsugi._tcp.local"
    size_t n = strlen(suyo), fin = strlen("." SERVICIO);
    if (!out->puerto || n <= fin || strcmp(suyo + n - fin, "." SERVICIO) != 0) return false;
    n -= fin;
    if (n >= sizeof out->nombre || !simple(suyo, n)) return false;
    memcpy(out->nombre, suyo, n);
    snprintf(out->direcciones[0], sizeof out->direcciones[0], "%s", ip);
    out->n = 1;
    return true;
}

// El mismo equipo contesta por cada red en la que está.
static int juntar(KCercano* todos, int n, const KCercano* c) {
    for (int i = 0; i < n; i++) {
        KCercano* t = &todos[i];
        if (strcmp(t->nombre, c->nombre) != 0 || strcmp(t->id, c->id) != 0 || t->puerto != c->puerto) continue;
        for (size_t k = 0; k < t->n; k++)
            if (strcmp(t->direcciones[k], c->direcciones[0]) == 0) return n;
        if (t->n < KBUSCAR_DIRECCIONES) memcpy(t->direcciones[t->n++], c->direcciones[0], sizeof c->direcciones[0]);
        return n;
    }
    if (n < KBUSCAR_MAX) todos[n++] = *c;
    return n;
}

static long long ahora_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int kbuscar_cercanos(KCercano out[KBUSCAR_MAX], int espera_ms, char* err, size_t err_size) {
    struct in_addr redes[REDES_MAX];
    size_t n_redes = 0;
    struct ifaddrs* todas = NULL;
    if (getifaddrs(&todas) != 0) {
        snprintf(err, err_size, "cannot see the networks of this computer: %s", strerror(errno));
        return -1;
    }
    for (struct ifaddrs* i = todas; i && n_redes < REDES_MAX; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && (i->ifa_flags & IFF_MULTICAST) &&
            !(i->ifa_flags & IFF_LOOPBACK)) redes[n_redes++] = ((struct sockaddr_in*)i->ifa_addr)->sin_addr;
    freeifaddrs(todas);
    if (!n_redes) {
        snprintf(err, err_size, "this computer is not in any network");
        return -1;
    }
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_in yo = { .sin_family = AF_INET }, grupo = { .sin_family = AF_INET, .sin_port = htons(PUERTO) };
    inet_pton(AF_INET, GRUPO, &grupo.sin_addr);
    if (fd < 0 || bind(fd, (struct sockaddr*)&yo, sizeof yo) != 0) {
        snprintf(err, err_size, "cannot search: %s", strerror(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &(int){ 255 }, sizeof(int));
    int n = 0, veces = 0;
    bool salio = false;
    long long inicio = ahora_ms(), hasta = inicio + espera_ms;
    for (long long t = inicio; t < hasta; t = ahora_ms()) {
        // Tres veces: por wifi se pierden.
        if (veces < 3 && t - inicio >= veces * 400) {
            veces++;
            for (size_t i = 0; i < n_redes; i++) {
                setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &redes[i], sizeof redes[i]);
                salio |= sendto(fd, PREGUNTA, sizeof PREGUNTA - 1, 0, (struct sockaddr*)&grupo, sizeof grupo) > 0;
            }
        }
        struct pollfd pf = { fd, POLLIN, 0 };
        if (poll(&pf, 1, (int)(hasta - t < 100 ? hasta - t : 100)) <= 0) continue;
        uint8_t d[1500];
        struct sockaddr_in de;
        socklen_t de_len = sizeof de;
        ssize_t len = recvfrom(fd, d, sizeof d, 0, (struct sockaddr*)&de, &de_len);
        if (len <= 0 || de.sin_port != htons(PUERTO)) continue;
        bool propio = false;
        for (size_t i = 0; i < n_redes; i++) propio |= redes[i].s_addr == de.sin_addr.s_addr;
        char ip[INET_ADDRSTRLEN];
        KCercano c;
        inet_ntop(AF_INET, &de.sin_addr, ip, sizeof ip);
        if (!propio && kbuscar_leer(d, (size_t)len, ip, &c)) n = juntar(out, n, &c);
    }
    close(fd);
    if (!salio) {
        snprintf(err, err_size, "the network does not let this computer search");
        return -1;
    }
    return n;
}
