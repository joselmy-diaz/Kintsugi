// kintsugi-installer: instala, quita y vuelve a firmar scripts del demonio.
//
// Corre con root (kintsugictl lo lanza con pkexec, acción
// org.kintsugi.install). Por eso:
//   - no abre ninguna ruta que elija el usuario: el script y su bytecode
//     llegan por la entrada estándar;
//   - comprueba el nombre, los permisos y los tamaños;
//   - solo escribe en las carpetas del sistema (--data solo sin pkexec,
//     para las pruebas).
//
// Uso:
//   kintsugi-installer [--data DIR] install NOMBRE [PERMISO ALCANCE]...   < paquete
//   kintsugi-installer [--data DIR] remove NOMBRE
//   kintsugi-installer [--data DIR] permissions NOMBRE [PERMISO ALCANCE]...
//   kintsugi-installer [--data DIR] remote-add NOMBRE SEGUNDOS [PERMISO ALCANCE | group GRUPO]...
//   kintsugi-installer [--data DIR] remote-remove NOMBRE
//   kintsugi-installer [--data DIR] gateway-setup|gateway-renew|gateway-off|gateway-status   (instalador_pasarela.c)
//   kintsugi-installer [--data DIR] access-...   (instalador_acceso.c; access-user-..., instalador_cuentas.c)
//   kintsugi-installer [--data DIR] serve        (instalador_remoto.c; lo arranca kintsugid)
//   kintsugi-installer [--data DIR] screen USER  (instalador_pantalla.c; también)
//   kintsugi-installer [--data DIR] terminal USER  (instalador_terminales.c; también)
// ALCANCE "-" es sin alcance. remote-add imprime el token remoto (base64, una
// línea) una sola vez: no se guarda en ningún sitio con su firma. El paquete es:
//   KINTSUGI-PACKAGE 1\npz LEN\n<bytes>\nkbc LEN\n<bytes>\n

#define _GNU_SOURCE
#include "instalador.h"
#include "demonio/token.h"
#include "utils/base64.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ARCHIVO_MAX (16u * 1024 * 1024)

static KRutas R;

#define fallo kinstalador_fallo

int kinstalador_fallo(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("❌ ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    return 1;
}

static char g_por[64];

void kinstalador_por(const char* quien) { snprintf(g_por, sizeof g_por, "%s", quien); }

void kinstalador_quien(char* out, size_t size) {
    if (g_por[0]) {
        snprintf(out, size, "%s", g_por);
        return;
    }
    const char* pk = getenv("PKEXEC_UID");
    uid_t uid = pk ? (uid_t)strtoul(pk, NULL, 10) : getuid();
    struct passwd* pw = getpwuid(uid);
    if (pw) snprintf(out, size, "%s", pw->pw_name);
    else snprintf(out, size, "uid %u", (unsigned)uid);
}

static void ahora_iso(char* out, size_t size) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, size, "%Y-%m-%dT%H:%M:%S", &tm);
}

static bool leer_exacto(FILE* f, char* buf, size_t n) {
    return fread(buf, 1, n, f) == n;
}

// Lee "ETIQUETA LEN\n<bytes>\n" de stdin.
static char* leer_parte(const char* etiqueta, size_t* len) {
    char cabecera[64];
    if (!fgets(cabecera, sizeof cabecera, stdin)) return NULL;
    char nombre[16];
    unsigned long n;
    if (sscanf(cabecera, "%15s %lu", nombre, &n) != 2 || strcmp(nombre, etiqueta) != 0 || n > ARCHIVO_MAX)
        return NULL;
    char* data = malloc(n + 1);
    if (!data || !leer_exacto(stdin, data, n) || fgetc(stdin) != '\n') {
        free(data);
        return NULL;
    }
    data[n] = '\0';
    *len = n;
    return data;
}

bool kinstalador_permisos(int argc, char** argv, bool remoto, KPermiso out[KPERMISOS_MAX], size_t* n) {
    if (argc % 2 != 0) {
        fallo("permissions come in pairs: PERMISSION SCOPE");
        return false;
    }
    *n = 0;
    for (int i = 0; i < argc; i += 2) {
        const char* alcance = strcmp(argv[i + 1], "-") == 0 ? "" : argv[i + 1];
        char err[256];
        if (!(remoto ? kpermiso_valido_remoto : kpermiso_valido)(argv[i], alcance, err, sizeof err)) {
            fallo("%s", err);
            return false;
        }
        if (*n >= KPERMISOS_MAX) {
            fallo("too many permissions (at most %d)", KPERMISOS_MAX);
            return false;
        }
        snprintf(out[*n].permiso, KPERMISO_MAX, "%s", argv[i]);
        snprintf(out[*n].alcance, KALCANCE_MAX, "%s", alcance);
        (*n)++;
    }
    return true;
}

// La serie del token nuevo, o -1. Solo empieza en 1 si no hay archivo: con uno
// que no se puede leer, los tokens saldrían con una serie ya vista y el
// demonio los rechazaría. El candado (hasta que acaba el proceso) evita que
// dos instalaciones a la vez usen la misma.
static int64_t siguiente_serie(void) {
    char candado[PATH_MAX + 8];
    snprintf(candado, sizeof candado, "%s.lock", R.serie);
    int fd = open(candado, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0 || flock(fd, LOCK_EX) != 0) {
        if (fd >= 0) close(fd);
        return -1;
    }
    int64_t serie = 0;
    char* texto = kleer_archivo(R.serie, 64, NULL, NULL, 0);
    if (texto) {
        char* fin;
        errno = 0;
        serie = strtoll(texto, &fin, 10);
        bool vale = fin != texto && errno == 0 && serie > 0 && serie < INT64_MAX && (*fin == '\0' || *fin == '\n');
        free(texto);
        if (!vale) return -1;
    } else {
        struct stat st;
        if (lstat(R.serie, &st) == 0 || errno != ENOENT) return -1;
    }
    serie++;
    char nuevo[32];
    int n = snprintf(nuevo, sizeof nuevo, "%lld\n", (long long)serie);
    char err[256];
    if (!kescribir_atomico(R.serie, nuevo, (size_t)n, 0644, err, sizeof err)) return -1;
    return serie;
}

static void rutas_de(const char* nombre, const char* ext, char* out, size_t size) {
    snprintf(out, size, "%s/%s.%s", R.scripts, nombre, ext);
}

static int firmar_y_guardar(KToken* t, const char* pz, size_t pz_len, const char* kbc, size_t kbc_len) {
    char err[256];
    if (mkdir(R.datos, 0755) != 0 && errno != EEXIST) return fallo("%s: %s", R.datos, strerror(errno));
    if (mkdir(R.scripts, 0755) != 0 && errno != EEXIST) return fallo("%s: %s", R.scripts, strerror(errno));
    if (!R.prueba && mkdir(KINTSUGI_DIR_CONF, 0755) != 0 && errno != EEXIST)
        return fallo("%s: %s", KINTSUGI_DIR_CONF, strerror(errno));
    if (!kclave_crear_si_falta(R.clave_privada, R.clave_publica, err, sizeof err)) return fallo("%s", err);

    ksha256_hex(pz, pz_len, t->sha256_pz);
    ksha256_hex(kbc, kbc_len, t->sha256_kbc);
    ahora_iso(t->instalado, sizeof t->instalado);
    kinstalador_quien(t->por, sizeof t->por);
    t->serie = siguiente_serie();
    if (t->serie < 0) return fallo("could not read or update %s", R.serie);

    char* token = ktoken_firmar(t, R.clave_privada, err, sizeof err);
    if (!token) return fallo("%s", err);
    char ruta[PATH_MAX + 80];
    // El token se escribe el último: el demonio reacciona a él.
    rutas_de(t->nombre, "pz", ruta, sizeof ruta);
    bool ok = kescribir_atomico(ruta, pz, pz_len, 0644, err, sizeof err);
    rutas_de(t->nombre, "kbc", ruta, sizeof ruta);
    ok = ok && kescribir_atomico(ruta, kbc, kbc_len, 0644, err, sizeof err);
    rutas_de(t->nombre, "token", ruta, sizeof ruta);
    ok = ok && kescribir_atomico(ruta, token, strlen(token), 0644, err, sizeof err);
    free(token);
    if (!ok) return fallo("%s", err);
    return 0;
}

static int instalar(const char* nombre, int argc, char** argv) {
    KToken t;
    memset(&t, 0, sizeof t);
    snprintf(t.nombre, sizeof t.nombre, "%s", nombre);
    if (!kinstalador_permisos(argc, argv, false, t.permisos, &t.n_permisos)) return 1;

    char cabecera[64];
    if (!fgets(cabecera, sizeof cabecera, stdin) || strcmp(cabecera, "KINTSUGI-PACKAGE 1\n") != 0)
        return fallo("the input is not a kintsugictl package");
    size_t pz_len = 0, kbc_len = 0;
    char* pz = leer_parte("pz", &pz_len);
    char* kbc = pz ? leer_parte("kbc", &kbc_len) : NULL;
    if (!pz || !kbc) {
        free(pz);
        free(kbc);
        return fallo("incomplete or too large package (at most %u bytes per file)", ARCHIVO_MAX);
    }
    int r = firmar_y_guardar(&t, pz, pz_len, kbc, kbc_len);
    free(pz);
    free(kbc);
    if (r == 0) printf("installed %s serial %lld\n", t.nombre, (long long)t.serie);
    return r;
}

static int quitar(const char* nombre) {
    char ruta[PATH_MAX + 80];
    rutas_de(nombre, "token", ruta, sizeof ruta);
    if (access(ruta, F_OK) != 0) return fallo("there is no installed script called \"%s\"", nombre);
    // Sin token el demonio lo detiene enseguida.
    if (unlink(ruta) != 0) return fallo("%s: %s", ruta, strerror(errno));
    rutas_de(nombre, "pz", ruta, sizeof ruta);
    unlink(ruta);
    rutas_de(nombre, "kbc", ruta, sizeof ruta);
    unlink(ruta);
    printf("removed %s\n", nombre);
    return 0;
}

static int permisos(const char* nombre, int argc, char** argv) {
    KToken t;
    memset(&t, 0, sizeof t);
    snprintf(t.nombre, sizeof t.nombre, "%s", nombre);
    if (!kinstalador_permisos(argc, argv, false, t.permisos, &t.n_permisos)) return 1;
    char ruta[PATH_MAX + 80], err[256];
    size_t pz_len, kbc_len;
    rutas_de(nombre, "pz", ruta, sizeof ruta);
    char* pz = kleer_archivo(ruta, ARCHIVO_MAX, &pz_len, err, sizeof err);
    if (!pz) return fallo("there is no installed script called \"%s\" (%s)", nombre, err);
    rutas_de(nombre, "kbc", ruta, sizeof ruta);
    char* kbc = kleer_archivo(ruta, ARCHIVO_MAX, &kbc_len, err, sizeof err);
    if (!kbc) {
        free(pz);
        return fallo("%s", err);
    }
    int r = firmar_y_guardar(&t, pz, pz_len, kbc, kbc_len);
    free(pz);
    free(kbc);
    if (r == 0) printf("signed %s serial %lld\n", t.nombre, (long long)t.serie);
    return r;
}

// ---------------------------------------------------------------------------
// Tokens remotos (para kintsugi-gateway)
// ---------------------------------------------------------------------------

static void ruta_remota(const char* nombre, char* out, size_t size) {
    snprintf(out, size, "%s/%s.json", R.remoto, nombre);
}

// Hace el token y guarda lo que puede; lo imprime.
static int remoto_firmar(const char* nombre, long long segundos, KAcceso* acceso) {
    KTokenRemoto t;
    memset(&t, 0, sizeof t);
    snprintf(t.nombre, sizeof t.nombre, "%s", nombre);
    char err[256];
    if (mkdir(R.datos, 0755) != 0 && errno != EEXIST) return fallo("%s: %s", R.datos, strerror(errno));
    if (mkdir(R.remoto, 0755) != 0 && errno != EEXIST) return fallo("%s: %s", R.remoto, strerror(errno));
    if (!R.prueba && mkdir(KINTSUGI_DIR_CONF, 0755) != 0 && errno != EEXIST)
        return fallo("%s: %s", KINTSUGI_DIR_CONF, strerror(errno));
    if (!kclave_crear_si_falta(R.clave_privada, R.clave_publica, err, sizeof err)) return fallo("%s", err);
    t.caduca = (int64_t)time(NULL) + segundos;
    ahora_iso(t.creado, sizeof t.creado);
    kinstalador_quien(t.por, sizeof t.por);
    t.serie = siguiente_serie();
    if (t.serie < 0) return fallo("could not read or update %s", R.serie);
    char* token = ktoken_remoto_firmar(&t, R.clave_privada, err, sizeof err);
    if (!token) return fallo("%s", err);
    // Solo el cuerpo (sin la firma): con él el demonio sabe qué token vale,
    // pero no sirve para conectarse.
    char* cuerpo = ktoken_remoto_cuerpo(&t);
    char ruta[PATH_MAX + 80];
    ruta_remota(nombre, ruta, sizeof ruta);
    // Primero el token: el de antes deja de valer antes de que cambie lo que puede.
    bool ok = cuerpo && kescribir_atomico(ruta, cuerpo, strlen(cuerpo), 0644, err, sizeof err);
    if (ok && !kinstalador_acceso_guardar(&R, acceso, "access.add", nombre)) {
        unlink(ruta);
        ok = false;
        snprintf(err, sizeof err, "the token was not created");
    }
    char* b64 = ok ? base64_encode(token, strlen(token)) : NULL;
    explicit_bzero(token, strlen(token));
    free(token);
    free(cuerpo);
    if (!ok || !b64) {
        free(b64);
        return fallo("%s", ok ? "out of memory" : err);
    }
    printf("%s\n", b64);
    free(b64);
    return 0;
}

static int remoto_crear(const char* nombre, int argc, char** argv) {
    if (argc < 1) return fallo("usage: remote-add NAME SECONDS [PERMISSION SCOPE]...");
    char* fin = NULL;
    long long segundos = strtoll(argv[0], &fin, 10);
    if (!fin || *fin || segundos <= 0 || segundos > KTOKEN_REMOTO_MAX_S)
        return fallo("the expiry must be between 1 second and 1 year");
    // Los grupos van como los permisos: "group" NOMBRE.
    const char* grupos[KACCESO_GRUPOS_DE_UNO];
    size_t n_grupos = 0;
    int quedan = 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "group") != 0) {
            argv[quedan++] = argv[i];
            argv[quedan++] = argv[i + 1];
        } else if (n_grupos == KACCESO_GRUPOS_DE_UNO) {
            return fallo("too many groups (at most %d)", KACCESO_GRUPOS_DE_UNO);
        } else {
            grupos[n_grupos++] = argv[i + 1];
        }
    }
    if (argc % 2 == 0) return fallo("permissions come in pairs: PERMISSION SCOPE");
    KPermiso p[KPERMISOS_MAX];
    size_t n = 0;
    if (!kinstalador_permisos(quedan - 1, argv + 1, true, p, &n)) return 1;
    // El token solo dice quién es; lo que puede va en access.json. Sin decir nada,
    // quien ya estaba sigue con lo que tenía.
    KAcceso acceso;
    if (!kinstalador_acceso_abrir(&R, &acceso)) return 1;
    char aerr[320] = "";
    // Se hereda del token que sustituye, no de alguien que ya se quitó.
    char suyo[PATH_MAX + 80];
    ruta_remota(nombre, suyo, sizeof suyo);
    bool vale = n || n_grupos || (kacceso_persona(&acceso, nombre) && access(suyo, F_OK) == 0);
    if (!vale) snprintf(aerr, sizeof aerr, "a remote token needs at least one permission (--allow) or group (--group)");
    if (vale && (n || n_grupos))
        vale = kacceso_poner(&acceso, nombre, p, n, aerr, sizeof aerr) &&
               kacceso_poner_grupos(&acceso, nombre, grupos, n_grupos, aerr, sizeof aerr);
    if (vale) vale = kacceso_encender(&acceso, nombre, true, aerr, sizeof aerr);
    int r = vale ? remoto_firmar(nombre, segundos, &acceso) : fallo("%s", aerr);
    kacceso_liberar(&acceso);
    return r;
}

static int remoto_quitar(const char* nombre) {
    char ruta[PATH_MAX + 80];
    ruta_remota(nombre, ruta, sizeof ruta);
    // Sin su cuerpo guardado el demonio ya no acepta el token (ni las conexiones abiertas).
    // Lo primero, aunque después falle access.json: repetir la orden acaba de quitarlo.
    bool token = unlink(ruta) == 0;
    if (!token && errno != ENOENT) return fallo("%s: %s", ruta, strerror(errno));
    KAcceso a;
    if (!kinstalador_acceso_abrir(&R, &a))
        return token ? fallo("the token was removed, but not what it could do: run it again when that is fixed") : 1;
    bool estaba = kacceso_quitar(&a, nombre);
    bool ok = !estaba || kinstalador_acceso_guardar(&R, &a, "access.remove", nombre);
    kacceso_liberar(&a);
    if (!token && !estaba) return fallo("there is no remote token called \"%s\"", nombre);
    if (!ok) return 1;
    printf("removed remote %s\n", nombre);
    return 0;
}

int main(int argc, char** argv) {
    umask(022);
    krutas_sistema(&R);
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "--data") == 0) {
        if (getenv("PKEXEC_UID")) return fallo("--data cannot be used with pkexec");
        char real[PATH_MAX];
        if (!realpath(argv[i + 1], real) || !krutas_datos(&R, real))
            return fallo("--data: invalid directory: %s", argv[i + 1]);
        i += 2;
    }
    bool pasarela = i < argc && strncmp(argv[i], "gateway-", 8) == 0;
    // Ver cómo está la pasarela no toca nada: es lo único que no pide root.
    if (!R.prueba && geteuid() != 0 && !(pasarela && strcmp(argv[i], "gateway-status") == 0))
        return fallo("root is needed. Use  kintsugictl install FILE.pz  (it asks for the password with polkit)");
    if (i + 1 == argc && strcmp(argv[i], "serve") == 0) return kinstalador_servir(&R);
    if (i + 2 == argc && strcmp(argv[i], "screen") == 0) return kinstalador_pantalla(&R, argv[i + 1]);
    if (i + 2 == argc && strcmp(argv[i], "terminal") == 0) return kinstalador_terminales(&R, argv[i + 1]);
    return kinstalador_orden(argc - i, argv + i);
}

int kinstalador_orden(int argc, char** argv) {
    int i = 0;
    bool pasarela = argc > 0 && strncmp(argv[0], "gateway-", 8) == 0;
    if (pasarela) return kinstalador_pasarela(&R, argv[i], argc - i - 1, argv + i + 1);
    if (i < argc && (!strcmp(argv[i], "access-share") || !strcmp(argv[i], "access-unshare")))
        return kinstalador_carpetas(&R, argv[i], argc - i - 1, argv + i + 1);
    if (i < argc && strncmp(argv[i], "access-user-", 12) == 0) return kinstalador_cuentas(&R, argv[i], argc - i - 1, argv + i + 1);
    if (i < argc && strncmp(argv[i], "access-", 7) == 0) return kinstalador_acceso(&R, argv[i], argc - i - 1, argv + i + 1);
    if (argc - i < 2) {
        fprintf(stderr, "Usage: kintsugi-installer [--data DIR] install|remove|permissions NAME [PERMISSION SCOPE]...\n"
                        "       kintsugi-installer [--data DIR] remote-add NAME SECONDS [PERMISSION SCOPE | group GROUP]...\n"
                        "       kintsugi-installer [--data DIR] remote-remove NAME\n"
                        "       kintsugi-installer [--data DIR] plugin-remove NAME\n"
                        "       kintsugi-installer [--data DIR] access-permissions|access-groups|access-enable|access-disable|"
                        "access-group|access-group-remove SERIAL NAME ...\n"
                        "       kintsugi-installer [--data DIR] access-admin|access-users|access-screen SERIAL on|off\n"
                        "       kintsugi-installer [--data DIR] access-user-add SERIAL NAME [FULL NAME] | access-user-password SERIAL NAME   < password\n"
                        "       kintsugi-installer [--data DIR] access-user-lock|access-user-unlock|access-user-remove SERIAL NAME\n"
                        "       kintsugi-installer [--data DIR] access-user-admin SERIAL NAME on|off\n"
                        "       kintsugi-installer [--data DIR] access-terminal SERIAL on USER|off\n"
                        "       kintsugi-installer [--data DIR] access-name SERIAL on NAME|off\n"
                        "       kintsugi-installer [--data DIR] access-share SERIAL FOLDER read|write visible|hidden\n"
                        "       kintsugi-installer [--data DIR] access-unshare SERIAL FOLDER\n"
                        "       kintsugi-installer [--data DIR] gateway-setup [--restart-daemon] | gateway-renew same-key|new-key | gateway-off | "
                        "gateway-status\n");
        return 2;
    }
    const char* orden = argv[i];
    const char* nombre = argv[i + 1];
    if (!knombre_valido(nombre))
        return fallo("invalid name: \"%s\" (lowercase letters, digits, '_' and '-', up to %d)", nombre, KNOMBRE_MAX);
    if (knombre_reservado(nombre) && !strcmp(orden, "install"))
        return fallo("\"%s\" is a reserved name: choose another (kintsugictl install FILE.pz --name NAME)", nombre);
    int resto = argc - i - 2;
    char** args = argv + i + 2;
    if (!strcmp(orden, "install")) return instalar(nombre, resto, args);
    if (!strcmp(orden, "remove")) return quitar(nombre);
    if (!strcmp(orden, "permissions")) return permisos(nombre, resto, args);
    if (!strcmp(orden, "remote-add")) return remoto_crear(nombre, resto, args);
    if (!strcmp(orden, "remote-remove")) return remoto_quitar(nombre);
    if (!strcmp(orden, "plugin-remove") && resto == 0) return kinstalador_quitar_plugin(&R, nombre);
    return fallo("unknown command: %s", orden);
}
