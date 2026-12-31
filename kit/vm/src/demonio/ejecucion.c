// Lo que hace falta del demonio al ejecutar un script en la sesión del
// usuario: los permisos de un script sin instalar, abrir una app instalada y
// el agente de polkit (demonio/ejecucion.h). Antes estaba en el cliente.
#define _GNU_SOURCE
#include "demonio/ejecucion.h"
#include "demonio/cliente.h"
#include "demonio/rutas.h"
#include "demonio/token.h"
#include "utils/json.h"
#include "logging.h"
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// ============================================================================
// Mensajes (en stderr, con colores si es una terminal y no hay NO_COLOR)
// ============================================================================

static const char* color(const char* codigo) {
    const char* no = getenv("NO_COLOR");
    if ((no && *no) || !isatty(STDERR_FILENO)) return "";
    return codigo;
}
#define ROJO     color("\x1b[31m")
#define VERDE    color("\x1b[32m")
#define AMARILLO color("\x1b[33m")
#define CIAN     color("\x1b[36m")
#define GRIS     color("\x1b[90m")
#define NEGRITA  color("\x1b[1m")
#define RESET    color("\x1b[0m")

static void error_msg(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void error_msg(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s✖%s ", ROJO, RESET);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static void warn_msg(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void warn_msg(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s⚠%s ", AMARILLO, RESET);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

// `texto` en `ancho` columnas (un carácter UTF-8 = una columna).
static void celda(FILE* f, const char* texto, int ancho) {
    int cols = 0;
    for (const unsigned char* p = (const unsigned char*)(texto ? texto : ""); *p; p++)
        if ((*p & 0xC0) != 0x80) cols++;
    fputs(texto ? texto : "", f);
    for (; cols < ancho; cols++) fputc(' ', f);
}

const char* kdemonio_datos_prueba(void) {
    const char* v = getenv("KINTSUGI_DATA");
    return v && *v ? v : NULL;
}

// ============================================================================
// Agente de polkit en la terminal (pkttyagent)
// ============================================================================

static pid_t g_agente = 0;
static pthread_mutex_t g_agente_lock = PTHREAD_MUTEX_INITIALIZER;

void kagente_parar(void) {
    pthread_mutex_lock(&g_agente_lock);
    if (g_agente > 0) {
        kill(g_agente, SIGTERM);
        waitpid(g_agente, NULL, 0);
        g_agente = 0;
    }
    pthread_mutex_unlock(&g_agente_lock);
}

// Arranca pkttyagent para este proceso: polkit preguntará la contraseña en
// esta misma terminal (también por SSH).
void kagente_iniciar(void) {
    if (!isatty(STDIN_FILENO) || kdemonio_datos_prueba()) return;
    pthread_mutex_lock(&g_agente_lock);
    if (g_agente) {
        pthread_mutex_unlock(&g_agente_lock);
        return;
    }
    int p[2];
    if (pipe(p) != 0) {
        pthread_mutex_unlock(&g_agente_lock);
        return;
    }
    pid_t yo = getpid();
    pid_t hijo = fork();
    if (hijo < 0) {
        close(p[0]);
        close(p[1]);
        pthread_mutex_unlock(&g_agente_lock);
        return;
    }
    if (hijo == 0) {
        close(p[0]);
        char pid_txt[32], fd_txt[16];
        snprintf(pid_txt, sizeof pid_txt, "%d", (int)yo);
        snprintf(fd_txt, sizeof fd_txt, "%d", p[1]);
        execlp("pkttyagent", "pkttyagent", "--process", pid_txt, "--notify-fd", fd_txt, "--fallback", (char*)NULL);
        _exit(127);
    }
    close(p[1]);
    // pkttyagent cierra notify-fd cuando ya está registrado.
    struct pollfd pf = { p[0], POLLIN, 0 };
    poll(&pf, 1, 3000);
    close(p[0]);
    g_agente = hijo;
    static bool registrado = false;
    if (!registrado) {
        atexit(kagente_parar);
        registrado = true;
    }
    pthread_mutex_unlock(&g_agente_lock);
}

void kdemonio_fin(void) {
    kcliente_sesion_cerrar();
    kagente_parar();
}

// ============================================================================
// Scripts sin instalar: permisos para esta ejecución
// ============================================================================

// Los módulos conectados por ruta (!# connect "./global.pz"): si el .pz del
// proyecto no es el que tiene instalado el demonio, sus cambios no se ven.
static void avisar_modulos_cambiados(const char* script, const KModuloConectado* modulos, size_t n) {
    bool alguno = false;
    for (size_t i = 0; i < n; i++) alguno = alguno || (modulos[i].ruta && *modulos[i].ruta);
    if (!alguno) return;
    char err[512];
    KValue r = kcliente_sesion_pedir("modules", 5000, err, sizeof err);
    KValue lista = dc_dict_get(r, "modules");
    for (size_t i = 0; i < n && dc_is_array(lista); i++) {
        const char* ruta = modulos[i].ruta;
        const char* nombre = modulos[i].modulo;
        if (!ruta || !*ruta || !nombre) continue;
        const char* instalado = NULL;
        for (uint32_t j = 0; j < dc_array_len(lista); j++) {
            KValue m = dc_array_get(lista, j);
            const char* mn = json_get_string(m, "name");
            if (mn && strcmp(mn, nombre) == 0) instalado = json_get_string(m, "sha256");
        }
        if (!instalado) continue;   // sin instalar: el aviso de "no cargado" ya lo explica
        size_t len;
        char motivo[256];
        char* texto = kleer_archivo(ruta, 16 * 1024 * 1024, &len, motivo, sizeof motivo);
        if (!texto) continue;
        char hash[65];
        ksha256_hex(texto, len, hash);
        free(texto);
        if (strcmp(hash, instalado) != 0) {
            const char* corto = strrchr(ruta, '/');
            warn_msg("%s changed after it was installed: the daemon still runs the old \"%s\".",
                     corto ? corto + 1 : ruta, nombre);
            warn_msg("Update it with: kintsugictl install %s", script);
        }
    }
    dc_release(r);
}

// En la sesión del usuario, un módulo conectado que el demonio no tiene en
// marcha es un error (en el demonio, en cambio, el script sigue y cada acceso
// da null: los scripts pueden arrancar en cualquier orden).
static bool comprobar_modulos_conectados(const char* script, const char* base, const KModuloConectado* modulos,
                                         size_t n) {
    if (n == 0) return true;
    char err[512];
    KValue r = kcliente_sesion_pedir("modules", 5000, err, sizeof err);
    KValue lista = dc_dict_get(r, "modules");
    if (!dc_is_array(lista)) {          // demonio viejo o sin respuesta: lo dirá el aviso de siempre
        dc_release(r);
        return true;
    }
    bool ok = true;
    for (size_t i = 0; i < n; i++) {
        const char* nombre = modulos[i].modulo;
        const char* ruta = modulos[i].ruta;
        bool hay = false;
        for (uint32_t j = 0; j < dc_array_len(lista) && !hay; j++) {
            const char* mn = json_get_string(dc_array_get(lista, j), "name");
            hay = mn && nombre && strcmp(mn, nombre) == 0;
        }
        if (hay) continue;
        ok = false;
        error_msg("%s connects the module \"%s\", but it is not running in the daemon.", base, nombre);
        if (ruta && *ruta) {
            const char* corto = strrchr(ruta, '/');
            fprintf(stderr, "  Install the program and its modules with: kintsugictl install %s\n"
                            "  (it installs %s as \"%s\"), or start it if it is installed: kintsugictl start %s\n",
                    script, corto ? corto + 1 : ruta, nombre, nombre);
        } else {
            fprintf(stderr, "  Install it with: kintsugictl install %s.pz, or start it if it is installed: "
                            "kintsugictl start %s\n", nombre, nombre);
        }
    }
    dc_release(r);
    return ok;
}

// Un hijo de vm.run trae en KINTSUGI_GRANT el pase de su padre: con él, el
// demonio le da los permisos que el padre ya tiene sin preguntar a polkit.
// false si no hay pase o no los cubre (entonces se piden como siempre).
static bool heredar_permisos(const char* pedir, const char* base) {
    const char* pase = getenv("KINTSUGI_GRANT");
    if (!pase || strlen(pase) != 64 || strspn(pase, "0123456789abcdef") != 64) return false;
    const char* resto = pedir + strlen("request");
    size_t n = strlen(resto) + 64 + 16;
    char* linea = malloc(n);
    if (!linea) return false;
    snprintf(linea, n, "inherit %s%s", pase, resto);
    char err[512];
    KValue r = kcliente_sesion_pedir(linea, 5000, err, sizeof err);
    free(linea);
    bool ok = kv_is_true(dc_dict_get(r, "ok"));
    if (ok) {
        LOG_INFO("%s: permissions inherited from the program that started it", base);
    } else {
        const char* e = json_get_string(r, "error");
        LOG_INFO("%s: cannot inherit the permissions (%s); asking for them", base, e ? e : err);
    }
    dc_release(r);
    return ok;
}

bool kdemonio_pedir_permisos(const char* script, const KPermisoPedido* permisos, size_t n,
                             const KModuloConectado* modulos, size_t n_modulos) {
    // Con un demonio remoto (otra máquina) valen los permisos del token: al
    // de esta máquina no se le pide nada.
    const char* remoto = getenv("KINTSUGI_REMOTE");
    if (remoto && *remoto) {
        const char* base = strrchr(script, '/');
        LOG_INFO("%s: using the remote daemon at %s (the token's permissions)", base ? base + 1 : script, remoto);
        return true;
    }
    JsonBuf linea;
    json_buf_init(&linea);
    json_buf_puts(&linea, "request");
    KPermiso lista[KPERMISOS_MAX];
    size_t nl = 0;
    for (size_t i = 0; i < n && nl < KPERMISOS_MAX; i++) {
        const char* alcance = permisos[i].alcance ? permisos[i].alcance : "";
        char err[256];
        if (!kpermiso_valido(permisos[i].permiso, alcance, err, sizeof err)) {
            error_msg("!# permission %s \"%s\": %s", permisos[i].permiso, alcance, err);
            json_buf_free(&linea);
            return false;
        }
        json_buf_printf(&linea, " %s %s", permisos[i].permiso, *alcance ? alcance : "-");
        snprintf(lista[nl].permiso, KPERMISO_MAX, "%s", permisos[i].permiso);
        snprintf(lista[nl].alcance, KALCANCE_MAX, "%s", alcance);
        nl++;
    }
    const char* base = strrchr(script, '/');
    base = base ? base + 1 : script;

    KCliError motivo;
    char err[512];
    if (!kcliente_sesion_abrir(&motivo, err, sizeof err)) {
        // Sin demonio el script corre igual: las llamadas a daemon.* darán null.
        warn_msg("%s uses the daemon (!# permission), but: %s", base, kcliente_motivo_texto(motivo));
        warn_msg("%s runs without the daemon; daemon calls give null.", base);
        json_buf_free(&linea);
        return true;
    }
    if (!comprobar_modulos_conectados(script, base, modulos, n_modulos)) {
        json_buf_free(&linea);
        return false;
    }
    if (heredar_permisos(linea.data, base)) {
        json_buf_free(&linea);
        avisar_modulos_cambiados(script, modulos, n_modulos);
        return true;
    }
    fprintf(stderr, "\n🔒 %s%s%s (%s, PID %d) asks for permission to:\n", NEGRITA, base, RESET, script,
            (int)getpid());
    for (size_t i = 0; i < nl; i++) {
        fprintf(stderr, "     %s●%s ", CIAN, RESET);
        celda(stderr, kpermiso_descripcion(lista[i].permiso), 31);
        fprintf(stderr, "%s\n", lista[i].alcance);
    }
    fprintf(stderr, "   %sOnly for this run; nothing is saved.%s\n", GRIS, RESET);
    fflush(stderr);
    kagente_iniciar();
    KValue r = kcliente_sesion_pedir(linea.data, KDEMONIO_ESPERA_AUT_MS, err, sizeof err);
    json_buf_free(&linea);
    if (kv_is_null(r)) {
        error_msg("%s", err);
        kagente_parar();
        return false;
    }
    bool ok = kv_is_true(dc_dict_get(r, "ok"));
    if (ok) {
        fprintf(stderr, "   %s✔ Granted.%s\n\n", VERDE, RESET);
        avisar_modulos_cambiados(script, modulos, n_modulos);
    } else {
        const char* e = json_get_string(r, "error");
        error_msg("%s", e ? e : "the permissions were not granted");
        fprintf(stderr, "  %s does not run without its permissions.\n", base);
    }
    dc_release(r);
    kagente_parar();
    return ok;
}

// ============================================================================
// Apps instaladas (!# app): se abren en la sesión del usuario
// ============================================================================

static void dir_scripts(char* out, size_t size) {
    const char* datos = kdemonio_datos_prueba();
    snprintf(out, size, "%s/scripts", datos ? datos : KINTSUGI_DIR_DATOS);
}

bool kdemonio_leer_directivas(const char* pz, KDirectives* out) {
    size_t len;
    char* texto = kleer_archivo(pz, 16u * 1024 * 1024, &len, NULL, 0);
    if (!texto) return false;
    kdirectives_read(texto, len, out);
    free(texto);
    return true;
}

// Pide al demonio los permisos del token. false si los negó; sin demonio la
// app corre igual (las llamadas a daemon.* dan null). En `sha256_kbc` deja el
// del .kbc que aprobó el administrador ("" sin demonio).
static bool pedir_permisos_app(const char* nombre, char sha256_kbc[65]) {
    sha256_kbc[0] = '\0';
    KCliError motivo;
    char err[512];
    if (!kcliente_sesion_abrir(&motivo, err, sizeof err)) {
        warn_msg("%s uses the daemon, but: %s", nombre, kcliente_motivo_texto(motivo));
        warn_msg("%s runs without the daemon; daemon calls give null.", nombre);
        return true;
    }
    kagente_iniciar();
    char linea[KNOMBRE_MAX + 16];
    snprintf(linea, sizeof linea, "run %s", nombre);
    KValue r = kcliente_sesion_pedir(linea, KDEMONIO_ESPERA_AUT_MS, err, sizeof err);
    kagente_parar();
    if (kv_is_null(r)) {
        error_msg("%s", err);
        return false;
    }
    bool ok = kv_is_true(dc_dict_get(r, "ok"));
    if (!ok) {
        const char* e = json_get_string(r, "error");
        error_msg("%s", e ? e : "the permissions were not granted");
        fprintf(stderr, "  %s does not run without its permissions.\n", nombre);
    } else {
        const char* sha = json_get_string(r, "sha256_kbc");
        if (!sha || strlen(sha) != 64) {
            error_msg("the daemon did not say which bytecode %s may run (restart the daemon)", nombre);
            ok = false;
        } else {
            memcpy(sha256_kbc, sha, 65);
        }
    }
    dc_release(r);
    return ok;
}

char* kdemonio_abrir_app(const char* nombre, size_t* len, char* ruta_pz, size_t ruta_size) {
    if (!nombre || !knombre_valido(nombre)) {
        error_msg("\"%s\" is not the name of an installed app (see: kintsugictl run)", nombre ? nombre : "");
        return NULL;
    }
    char dir[PATH_MAX], ruta_kbc[PATH_MAX + 80], token[PATH_MAX + 80];
    dir_scripts(dir, sizeof dir);
    snprintf(ruta_kbc, sizeof ruta_kbc, "%s/%s.kbc", dir, nombre);
    snprintf(token, sizeof token, "%s/%s.token", dir, nombre);
    snprintf(ruta_pz, ruta_size, "%s/%s.pz", dir, nombre);
    if (access(token, F_OK) != 0) {
        error_msg("there is no installed app called \"%s\". Install it with: kintsugictl install FILE.pz", nombre);
        return NULL;
    }
    KDirectives declara;
    if (!kdemonio_leer_directivas(ruta_pz, &declara) || !declara.app) {
        error_msg("\"%s\" is not an app (it has no  !# app ); see it with: kintsugictl status", nombre);
        return NULL;
    }
    char sha256_kbc[65];
    if (!pedir_permisos_app(nombre, sha256_kbc)) return NULL;

    // Con permisos, solo el bytecode que aprobó el administrador: se lee una
    // vez, se comprueba y se ejecuta lo leído (no se vuelve a abrir).
    char err[256];
    char* datos = kleer_archivo(ruta_kbc, 64u * 1024 * 1024, len, err, sizeof err);
    if (!datos) {
        error_msg("could not read %s (install it again): %s", ruta_kbc, err);
        return NULL;
    }
    if (sha256_kbc[0]) {
        char hash[65];
        ksha256_hex(datos, *len, hash);
        if (strcmp(hash, sha256_kbc) != 0) {
            free(datos);
            error_msg("%s is not the bytecode installed for %s; it does not run with its permissions", ruta_kbc,
                      nombre);
            return NULL;
        }
    }
    return datos;
}
