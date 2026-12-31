#define _GNU_SOURCE
#include "demonio/token.h"
#include "utils/json.h"
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

// ============================================================================
// Nombres, claves y permisos
// ============================================================================

bool knombre_valido(const char* nombre) {
    if (!nombre || !*nombre || *nombre == '-') return false;
    size_t n = 0;
    for (const char* p = nombre; *p; p++, n++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return n <= KNOMBRE_MAX;
}

bool knombre_reservado(const char* nombre) {
    static const char* const reservados[] = { "tmp", "daemon", "kintsugi" };
    for (size_t i = 0; nombre && i < sizeof reservados / sizeof reservados[0]; i++)
        if (strcmp(nombre, reservados[i]) == 0) return true;
    return false;
}

bool kclave_valida(const char* clave) {
    if (!clave || !*clave) return false;
    size_t n = 0;
    for (const char* p = clave; *p; p++, n++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '.' || c == '-')) return false;
    }
    return n <= KCLAVE_MAX;
}

// Patrón de claves: como una clave, pero admite '*'.
static bool patron_valido(const char* patron) {
    if (!patron || !*patron || strlen(patron) >= KALCANCE_MAX) return false;
    for (const char* p = patron; *p; p++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '.' || c == '-' || c == '*')) return false;
    }
    return true;
}

bool kcarpeta_valida(const char* c) {
    if (!c || c[0] != '/' || !c[1] || strlen(c) >= KALCANCE_MAX || strpbrk(c, "*?[]\\\"")) return false;
    for (const char* p = c; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7f) return false;
    while (*c) {   // en cada '/': ni vacía, ni "." ni ".."
        size_t n = strcspn(++c, "/");
        if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) return false;
        c += n;
    }
    return true;
}

bool kcarpeta_dentro(const char* carpeta, const char* ruta) {
    size_t n = strlen(carpeta);
    return strncmp(carpeta, ruta, n) == 0 && (ruta[n] == '\0' || ruta[n] == '/');
}

static bool es_de_archivos(const char* permiso) { return strncmp(permiso, "shares.", 7) == 0; }

static const struct {
    const char* nombre;
    const char* descripcion;
    bool con_alcance;
} PERMISOS[] = {
    { "state.read",      "Read the global state",        true  },
    { "state.write",     "Write to the global state",    true  },
    { "state.delete",    "Delete from the global state", true  },
    { "scripts.view",    "See the other scripts",        false },
    { "scripts.control", "Reload or stop scripts",       true  },
    { "system.view",     "See memory, disks, processes and services", false },
    { "modules.use",     "Use a module",                 true  },
    { "screen.show",     "Show an app on the screen of this computer", true },
    // Solo en las carpetas compartidas (kintsugictl access share).
    { "shares.read",     "See the files of a shared folder",      true },
    { "shares.write",    "Change the files of a shared folder",   true },
    // Memoria de las VMs del demonio: siempre con contraseña de administrador.
    { "memory.read",     "Read the variables of other scripts",   true },
    { "memory.write",    "Change the variables of other scripts", true },
};
#define N_PERMISOS (sizeof PERMISOS / sizeof PERMISOS[0])

bool kpermiso_valido(const char* permiso, const char* alcance, char* err, size_t err_size) {
    if (!alcance) alcance = "";
    if (permiso && strcmp(permiso, KPERMISO_ADMIN) == 0) {
        ERR("admin is only for other computers (kintsugictl access allow NAME admin): a script says what it needs");
        return false;
    }
    if (permiso && strcmp(permiso, KPERMISO_TERMINAL) == 0) {
        ERR(KPERMISO_TERMINAL " is only for other computers (kintsugictl access allow NAME " KPERMISO_TERMINAL ")");
        return false;
    }
    for (size_t i = 0; i < N_PERMISOS; i++) {
        if (!permiso || strcmp(permiso, PERMISOS[i].nombre) != 0) continue;
        if (!PERMISOS[i].con_alcance) {
            if (*alcance && strcmp(alcance, "*") != 0) {
                ERR("%s takes no scope", permiso);
                return false;
            }
            return true;
        }
        if (es_de_archivos(permiso)) {
            if (strcmp(alcance, "*") == 0 || kcarpeta_valida(alcance)) return true;
            ERR("%s needs a folder like \"/home/ana/Documents\", or \"*\" for every shared folder", permiso);
            return false;
        }
        if (!patron_valido(alcance)) {
            ERR("%s needs a scope like \"sensors.*\" or \"*\" (letters, digits, . _ - *)", permiso);
            return false;
        }
        return true;
    }
    ERR("unknown permission: %s (there are state.read, state.write, state.delete, scripts.view, "
        "scripts.control, system.view, modules.use, screen.show, shares.read, shares.write, memory.read and memory.write)",
        permiso ? permiso : "");
    return false;
}

bool kpermiso_valido_remoto(const char* permiso, const char* alcance, char* err, size_t err_size) {
    if (permiso && (strcmp(permiso, KPERMISO_ADMIN) == 0 || strcmp(permiso, KPERMISO_TERMINAL) == 0)) {
        if (!alcance || !*alcance) return true;
        ERR("%s takes no scope", permiso);
        return false;
    }
    if (!kpermiso_valido(permiso, alcance, err, err_size)) return false;
    if (strncmp(permiso, "memory.", 7) != 0) return true;   // la memoria de los scripts solo se ve en el propio equipo
    ERR("%s cannot be given to other computers", permiso);
    return false;
}

const char* kpermiso_descripcion(const char* permiso) {
    if (permiso && strcmp(permiso, KPERMISO_ADMIN) == 0) return "Everything that can be done from another computer";
    if (permiso && strcmp(permiso, KPERMISO_TERMINAL) == 0) return "Open a terminal on this computer, as the user chosen for it";
    for (size_t i = 0; permiso && i < N_PERMISOS; i++)
        if (strcmp(permiso, PERMISOS[i].nombre) == 0) return PERMISOS[i].descripcion;
    return permiso ? permiso : "";
}

bool kpermiso_cubre(const KPermiso* lista, size_t n, const char* permiso, const char* objetivo) {
    if (!permiso) return false;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(lista[i].permiso, KPERMISO_ADMIN) == 0 && strncmp(permiso, "memory.", 7) != 0) return true;
        if (strcmp(lista[i].permiso, permiso) != 0) continue;
        const char* alcance = lista[i].alcance;
        if (!*alcance || strcmp(alcance, "*") == 0) return true;
        if (es_de_archivos(permiso)) {
            if (objetivo && kcarpeta_dentro(alcance, objetivo)) return true;
            continue;
        }
        if (objetivo && fnmatch(alcance, objetivo, 0) == 0) return true;
    }
    return false;
}

// ============================================================================
// Archivos
// ============================================================================

char* kleer_archivo(const char* ruta, size_t max, size_t* len, char* err, size_t err_size) {
    int fd = open(ruta, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        ERR("%s: %s", ruta, strerror(errno));
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ERR("%s: not a regular file", ruta);
        close(fd);
        return NULL;
    }
    if ((size_t)st.st_size > max) {
        ERR("%s: too large (at most %zu bytes)", ruta, max);
        close(fd);
        return NULL;
    }
    char* data = malloc((size_t)st.st_size + 1);
    size_t total = 0;
    while (data && total < (size_t)st.st_size) {
        ssize_t n = read(fd, data + total, (size_t)st.st_size - total);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fd);
    if (!data || total != (size_t)st.st_size) {
        ERR("%s: could not read it", ruta);
        free(data);
        return NULL;
    }
    data[total] = '\0';
    if (len) *len = total;
    return data;
}

bool kescribir_atomico(const char* ruta, const void* data, size_t len, unsigned modo,
                       char* err, size_t err_size) {
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", ruta);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, modo);
    if (fd < 0) {
        ERR("%s: %s", tmp, strerror(errno));
        return false;
    }
    const char* p = data;
    size_t left = len;
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ERR("%s: %s", tmp, strerror(errno));
            close(fd);
            unlink(tmp);
            return false;
        }
        p += n;
        left -= (size_t)n;
    }
    // El modo pedido aunque la umask lo recorte.
    if (fchmod(fd, modo) != 0 || fsync(fd) != 0) {
        ERR("%s: %s", tmp, strerror(errno));
        close(fd);
        unlink(tmp);
        return false;
    }
    close(fd);
    if (rename(tmp, ruta) != 0) {
        ERR("%s: %s", ruta, strerror(errno));
        unlink(tmp);
        return false;
    }
    return true;
}

// ============================================================================
// SHA-256 (FIPS 180-4), en C: la biblioteca de la VM no enlaza OpenSSL, que
// cuesta ~0,8 ms al arrancar cada proceso. Firmar y verificar tokens, que
// sí lo usan, están en firma.c (solo en kintsugid y kintsugi-installer).
// ============================================================================

static const uint32_t SHA_K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define SHA_ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

// Un bloque de 64 bytes.
static void sha256_bloque(uint32_t h[8], const unsigned char* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = SHA_ROTR(w[i - 15], 7) ^ SHA_ROTR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = SHA_ROTR(w[i - 2], 17) ^ SHA_ROTR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (SHA_ROTR(e, 6) ^ SHA_ROTR(e, 11) ^ SHA_ROTR(e, 25)) + ((e & f) ^ (~e & g)) + SHA_K[i] + w[i];
        uint32_t t2 = (SHA_ROTR(a, 2) ^ SHA_ROTR(a, 13) ^ SHA_ROTR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void ksha256_hex(const void* data, size_t len, char out[65]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const unsigned char* p = data;
    size_t resto = len;
    for (; resto >= 64; resto -= 64, p += 64) sha256_bloque(h, p);
    // El final: lo que queda, 0x80, ceros y el largo en bits (64 bits, big endian).
    unsigned char ultimo[128] = {0};
    memcpy(ultimo, p, resto);
    ultimo[resto] = 0x80;
    size_t n = resto + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) ultimo[n - 1 - i] = (unsigned char)(bits >> (i * 8));
    sha256_bloque(h, ultimo);
    if (n == 128) sha256_bloque(h, ultimo + 64);
    static const char HEX[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        unsigned char byte = (unsigned char)(h[i / 4] >> (24 - (i % 4) * 8));
        out[i * 2] = HEX[byte >> 4];
        out[i * 2 + 1] = HEX[byte & 15];
    }
    out[64] = '\0';
}

// ============================================================================
// Los cuerpos de los tokens (la firma está en firma.c)
// ============================================================================

void kpermisos_json(JsonBuf* b, const KPermiso* p, size_t n) {
    json_buf_puts(b, "[");
    for (size_t i = 0; i < n; i++) {
        if (i) json_buf_puts(b, ",");
        json_buf_puts(b, "{\"permission\":");
        json_put_string(b, p[i].permiso);
        json_buf_puts(b, ",\"scope\":");
        json_put_string(b, p[i].alcance);
        json_buf_puts(b, "}");
    }
    json_buf_puts(b, "]");
}

// Un campo de texto del token; false si falta o no cabe.
static bool leer_texto(KValue obj, const char* campo, char* dst, size_t size) {
    const char* src = json_get_string(obj, campo);
    if (!src || strlen(src) >= size) return false;
    memcpy(dst, src, strlen(src) + 1);
    return true;
}

// "permissions": todos válidos, o false.
static bool leer_permisos(KValue obj, bool remoto, KPermiso out[KPERMISOS_MAX], size_t* n) {
    return kpermisos_leer(dc_dict_get(obj, "permissions"), remoto, out, n);
}

bool kpermisos_leer(KValue permisos, bool remoto, KPermiso out[KPERMISOS_MAX], size_t* n) {
    if (!dc_is_array(permisos) || dc_array_len(permisos) > KPERMISOS_MAX) return false;
    for (uint32_t i = 0; i < dc_array_len(permisos); i++) {
        KValue p = dc_array_get(permisos, i);
        if (!leer_texto(p, "permission", out[i].permiso, sizeof out[i].permiso) ||
            !leer_texto(p, "scope", out[i].alcance, sizeof out[i].alcance) ||
            !(remoto ? kpermiso_valido_remoto : kpermiso_valido)(out[i].permiso, out[i].alcance, NULL, 0)) return false;
        *n = i + 1;
    }
    return true;
}

// El objeto de un token de esta versión con nombre y serie, o KV_NULL con el error.
static KValue abrir_cuerpo(const char* json, size_t len, char nombre[KNOMBRE_MAX + 1], int64_t* serie,
                           const char* faltan, char* err, size_t err_size) {
    KValue obj;
    char perr[96] = "not an object";
    if (!json_parse(json, len, &obj, perr, sizeof perr) || !dc_is_dict(obj)) {
        ERR("the token is not valid JSON: %s", perr);
        dc_release(obj);
        return KV_NULL;
    }
    int64_t version = 0;
    if (json_get_int(obj, "version", &version) && version == KTOKEN_VERSION &&
        leer_texto(obj, "name", nombre, KNOMBRE_MAX + 1) && knombre_valido(nombre) &&
        json_get_int(obj, "serial", serie)) return obj;
    ERR("%s", faltan);
    dc_release(obj);
    return KV_NULL;
}

static bool es_hex64(const char* s) {
    return strlen(s) == 64 && strspn(s, "0123456789abcdef") == 64;
}

char* ktoken_cuerpo(const KToken* t) {
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"version\":%d,\"name\":", KTOKEN_VERSION);
    json_put_string(&b, t->nombre);
    json_buf_puts(&b, ",\"sha256_pz\":");
    json_put_string(&b, t->sha256_pz);
    json_buf_puts(&b, ",\"sha256_kbc\":");
    json_put_string(&b, t->sha256_kbc);
    json_buf_puts(&b, ",\"permissions\":");
    kpermisos_json(&b, t->permisos, t->n_permisos);
    json_buf_puts(&b, ",\"installed\":");
    json_put_string(&b, t->instalado);
    json_buf_puts(&b, ",\"by\":");
    json_put_string(&b, t->por);
    json_buf_printf(&b, ",\"serial\":%lld}", (long long)t->serie);
    return json_buf_take(&b);
}

bool ktoken_cuerpo_leer(const char* json, size_t len, KToken* out, char* err, size_t err_size) {
    static const char FALTAN[] = "the token has missing or invalid fields";
    memset(out, 0, sizeof *out);
    KValue obj = abrir_cuerpo(json, len, out->nombre, &out->serie, FALTAN, err, err_size);
    if (!dc_is_dict(obj)) return false;
    bool ok = leer_texto(obj, "sha256_pz", out->sha256_pz, sizeof out->sha256_pz) && es_hex64(out->sha256_pz) &&
              leer_texto(obj, "sha256_kbc", out->sha256_kbc, sizeof out->sha256_kbc) && es_hex64(out->sha256_kbc) &&
              leer_permisos(obj, false, out->permisos, &out->n_permisos);
    leer_texto(obj, "installed", out->instalado, sizeof out->instalado);   // informativos: pueden faltar
    leer_texto(obj, "by", out->por, sizeof out->por);
    dc_release(obj);
    if (!ok) ERR("%s", FALTAN);
    return ok;
}

char* ktoken_remoto_cuerpo(const KTokenRemoto* t) {
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"version\":%d,\"kind\":\"remote\",\"name\":", KTOKEN_VERSION);
    json_put_string(&b, t->nombre);
    json_buf_puts(&b, ",\"permissions\":");
    kpermisos_json(&b, t->permisos, t->n_permisos);
    json_buf_printf(&b, ",\"expires\":%lld,\"created\":", (long long)t->caduca);
    json_put_string(&b, t->creado);
    json_buf_puts(&b, ",\"by\":");
    json_put_string(&b, t->por);
    json_buf_printf(&b, ",\"serial\":%lld}", (long long)t->serie);
    return json_buf_take(&b);
}

bool ktoken_remoto_cuerpo_leer(const char* json, size_t len, KTokenRemoto* out, char* err, size_t err_size) {
    static const char FALTAN[] = "the remote token has missing or invalid fields";
    memset(out, 0, sizeof *out);
    KValue obj = abrir_cuerpo(json, len, out->nombre, &out->serie, FALTAN, err, err_size);
    if (!dc_is_dict(obj)) return false;
    const char* tipo = json_get_string(obj, "kind");
    bool ok = tipo && strcmp(tipo, "remote") == 0 &&
              json_get_int(obj, "expires", &out->caduca) && out->caduca > 0 &&
              leer_permisos(obj, true, out->permisos, &out->n_permisos);
    leer_texto(obj, "created", out->creado, sizeof out->creado);   // informativos: pueden faltar
    leer_texto(obj, "by", out->por, sizeof out->por);
    dc_release(obj);
    if (!ok) ERR("%s", FALTAN);
    return ok;
}
