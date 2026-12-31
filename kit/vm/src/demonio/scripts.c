#define _GNU_SOURCE
#include "interno.h"
#include "VMInstruction.h"
#include "scheduler.h"
#include "waiter.h"
#include "logging.h"
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)
#define ARCHIVO_MAX (16u * 1024 * 1024)
#define REINICIOS_MAX 3

// ============================================================================
// Scripts
// ============================================================================

static KScript* script_obtener(const char* nombre) {
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(nombre);
    if (!s) {
        void* lista = realloc(D.scripts, (D.n_scripts + 1) * sizeof *D.scripts);
        s = lista ? calloc(1, sizeof *s) : NULL;
        if (lista) D.scripts = lista;
        if (s) {
            snprintf(s->nombre, sizeof s->nombre, "%s", nombre);
            s->estado = KS_DETENIDO;
            kmodulo_iniciar(&s->modulo);
            D.scripts[D.n_scripts++] = s;
        }
    }
    pthread_mutex_unlock(&D.lock);
    return s;
}

// Detiene la VM del script (si tiene). Solo el hilo principal.
static void detener_vm(KScript* s) {
    struct VM* vm = s->vm;
    if (!vm) return;
    kmodulo_parar(s);                // si es un módulo que sirve
    atomic_store(&s->parando, true);
    vm_scheduler_detach(vm);         // espera a que ningún worker la ejecute
    pthread_mutex_lock(&D.lock);
    s->vm = NULL;
    pthread_mutex_unlock(&D.lock);
    // Sus esperas (await, daemon.wait) se cancelan sin bloquear este hilo:
    // queda como zombi hasta que el servicio las suelte (enseguida).
    waiter_cancel_owner(vm, 0);
    if (atomic_load(&vm->pending_waiters) > 0) {
        void* z = realloc(D.zombis, (D.n_zombis + 1) * sizeof *D.zombis);
        if (z) {
            D.zombis = z;
            D.zombis[D.n_zombis++] = vm;
            return;
        }
    }
    vm_destroy(vm);
}

void kscripts_liberar_zombis(bool todos) {
    size_t quedan = 0;
    for (size_t i = 0; i < D.n_zombis; i++) {
        struct VM* vm = D.zombis[i];
        if (todos || atomic_load(&vm->pending_waiters) == 0) vm_destroy(vm);
        else D.zombis[quedan++] = vm;
    }
    D.n_zombis = quedan;
    if (quedan == 0) {
        free(D.zombis);
        D.zombis = NULL;
    }
}

// Marca el token como no válido (sin VM).
static void token_rechazado(KScript* s, const char* motivo) {
    detener_vm(s);
    pthread_mutex_lock(&D.lock);
    s->token_ok = false;
    s->estado = KS_TOKEN_NO_VALIDO;
    s->proximo_reinicio = 0;
    snprintf(s->motivo, sizeof s->motivo, "%s", motivo);
    pthread_mutex_unlock(&D.lock);
    LOG_WARN("%s: invalid token: %s", s->nombre, motivo);
}

static bool archivo_de_root(const char* ruta, char* err, size_t err_size) {
    if (D.op.rutas.prueba) return true;
    struct stat st;
    if (lstat(ruta, &st) != 0) {
        ERR("%s: %s", ruta, strerror(errno));
        return false;
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022)) {
        ERR("%s must be owned by root and not writable by others", ruta);
        return false;
    }
    return true;
}

// Comprueba el token y los archivos. Devuelve false con el motivo.
static bool verificar(const char* nombre, KToken* token, KDirectives* declara, char* motivo, size_t motivo_size) {
    char ruta_token[PATH_MAX + 80], ruta_pz[PATH_MAX + 80], ruta_kbc[PATH_MAX + 80];
    const char* dir = D.op.rutas.scripts;
    snprintf(ruta_token, sizeof ruta_token, "%s/%s.token", dir, nombre);
    snprintf(ruta_pz, sizeof ruta_pz, "%s/%s.pz", dir, nombre);
    snprintf(ruta_kbc, sizeof ruta_kbc, "%s/%s.kbc", dir, nombre);

    if (knombre_reservado(nombre)) {
        snprintf(motivo, motivo_size, "\"%s\" is a reserved name: install it again with another name", nombre);
        return false;
    }
    if (!archivo_de_root(ruta_token, motivo, motivo_size) ||
        !archivo_de_root(ruta_pz, motivo, motivo_size) ||
        !archivo_de_root(ruta_kbc, motivo, motivo_size)) return false;

    size_t len;
    char* texto = kleer_archivo(ruta_token, 64 * 1024, &len, motivo, motivo_size);
    if (!texto) return false;
    bool ok = ktoken_leer(texto, len, D.op.rutas.clave_publica, token, motivo, motivo_size);
    free(texto);
    if (!ok) return false;
    if (strcmp(token->nombre, nombre) != 0) {
        snprintf(motivo, motivo_size, "the token belongs to \"%s\", not \"%s\"", token->nombre, nombre);
        return false;
    }
    char hash[65];
    char* pz = kleer_archivo(ruta_pz, ARCHIVO_MAX, &len, motivo, motivo_size);
    if (!pz) return false;
    ksha256_hex(pz, len, hash);
    kdirectives_read(pz, len, declara);
    free(pz);
    if (strcmp(hash, token->sha256_pz) != 0) {
        snprintf(motivo, motivo_size, "the .pz does not match the token (changed by hand?)");
        return false;
    }
    // Sin entender todas sus directivas no se sabe si es una app o un módulo.
    // `for users` lo cumple quien atiende a un navegador (kintsugictl module),
    // no el demonio: con él lo usaría cualquiera.
    if (declara->unknown[0] || declara->audience) {
        snprintf(motivo, motivo_size, "the daemon does not know !# %s: change it in the script and install it again",
                 declara->unknown[0] ? declara->unknown : "export ... for");
        return false;
    }
    if (declara->app && declara->module) {
        snprintf(motivo, motivo_size, "it has both !# app and !# module: a script is one or the other");
        return false;
    }
    char* kbc = kleer_archivo(ruta_kbc, ARCHIVO_MAX, &len, motivo, motivo_size);
    if (!kbc) return false;
    ksha256_hex(kbc, len, hash);
    free(kbc);
    if (strcmp(hash, token->sha256_kbc) != 0) {
        snprintf(motivo, motivo_size, "the .kbc does not match the token (changed by hand?)");
        return false;
    }
    int64_t vista = kseries_vista(nombre);
    if (token->serie < vista) {
        snprintf(motivo, motivo_size, "old token (serial %lld; %lld was already seen)",
                 (long long)token->serie, (long long)vista);
        return false;
    }
    return true;
}

static void arrancar(KScript* s) {
    char ruta_kbc[PATH_MAX + 80], nombre_vm[KNOMBRE_MAX + 16];
    snprintf(ruta_kbc, sizeof ruta_kbc, "%s/%s.kbc", D.op.rutas.scripts, s->nombre);
    // Prefijo para que el contexto en root no choque con un plugin (console...).
    snprintf(nombre_vm, sizeof nombre_vm, "$demonio$%s", s->nombre);
    struct VM* vm = createVm(nombre_vm, ruta_kbc, false);
    if (!vm) {
        pthread_mutex_lock(&D.lock);
        s->estado = KS_ERROR;
        snprintf(s->ultimo_error, sizeof s->ultimo_error, "could not load %s.kbc: install the script again", s->nombre);
        pthread_mutex_unlock(&D.lock);
        LOG_ERROR("%s: could not load the bytecode", s->nombre);
        return;
    }
    pthread_mutex_lock(&D.lock);
    s->vm = vm;
    s->estado = KS_EJECUTANDO;
    s->inicio = time(NULL);
    s->hubo_error = false;
    s->ultimo_error[0] = '\0';
    s->proximo_reinicio = 0;
    atomic_store(&s->parando, false);
    pthread_mutex_unlock(&D.lock);
    vm_scheduler_attach(vm, s->nombre);
    LOG_INFO("%s: running (serial %lld, %zu permissions)", s->nombre,
             (long long)s->token.serie, s->token.n_permisos);
}

// Comprueba el token y (re)arranca el script.
static void cargar(const char* nombre, bool reinicio) {
    KScript* s = script_obtener(nombre);
    if (!s) return;
    KToken token;
    KDirectives declara;
    char motivo[256];
    if (!verificar(nombre, &token, &declara, motivo, sizeof motivo)) {
        token_rechazado(s, motivo);
        return;
    }
    detener_vm(s);
    kseries_anotar(nombre, token.serie);
    if (declara.exports_cut)
        LOG_WARN("%s: !# export: only the first %d names are exported", nombre, KDIRECTIVES_EXPORTS_MAX);
    pthread_mutex_lock(&D.lock);
    s->token = token;
    s->token_ok = true;
    s->modulo.declara = declara;
    s->motivo[0] = '\0';
    if (!reinicio) s->reinicios = 0;
    if (s->modulo.declara.app) {
        // Una app abre ventanas en la sesión de quien la usa: aquí solo se
        // guarda su token (kintsugictl run NOMBRE pide sus permisos).
        s->estado = KS_APP;
        s->proximo_reinicio = 0;
        pthread_mutex_unlock(&D.lock);
        LOG_INFO("%s: app (open it with: kintsugictl run %s)", nombre, nombre);
        return;
    }
    pthread_mutex_unlock(&D.lock);
    arrancar(s);
}

static void quitar(const char* nombre) {
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(nombre);
    pthread_mutex_unlock(&D.lock);
    if (!s) return;
    detener_vm(s);
    pthread_mutex_lock(&D.lock);
    for (size_t i = 0; i < D.n_scripts; i++) {
        if (D.scripts[i] == s) {
            D.scripts[i] = D.scripts[--D.n_scripts];
            break;
        }
    }
    pthread_mutex_unlock(&D.lock);
    // Con el token no válido no se sabe qué era: no se borra nada.
    if (!s->token_ok) kmodulo_avisar_datos(nombre);
    else if (s->modulo.declara.module) kmodulo_borrar_datos(nombre);
    kregistro_liberar(&s->registro);
    kmodulo_destruir(&s->modulo);
    free(s);
    LOG_INFO("%s: removed", nombre);
}

static bool nombre_de_token(const char* archivo, char* nombre, size_t size) {
    size_t n = strlen(archivo);
    if (n <= 6 || strcmp(archivo + n - 6, ".token") != 0 || n - 6 >= size) return false;
    memcpy(nombre, archivo, n - 6);
    nombre[n - 6] = '\0';
    return knombre_valido(nombre);
}

void kscripts_cargar_todos(void) {
    DIR* dir = opendir(D.op.rutas.scripts);
    if (!dir) {
        LOG_WARN("Cannot open %s: %s", D.op.rutas.scripts, strerror(errno));
        return;
    }
    struct dirent* e;
    while ((e = readdir(dir))) {
        char nombre[KNOMBRE_MAX + 1];
        if (nombre_de_token(e->d_name, nombre, sizeof nombre)) cargar(nombre, false);
    }
    closedir(dir);
}

void kscripts_evento(const char* archivo, bool borrado) {
    char nombre[KNOMBRE_MAX + 1];
    if (!nombre_de_token(archivo, nombre, sizeof nombre)) return;
    if (borrado) quitar(nombre);
    else cargar(nombre, false);
}

void kscripts_revisar(void) {
    time_t ahora = time(NULL);
    for (size_t i = 0; i < D.n_scripts; i++) {
        KScript* s = D.scripts[i];
        if (s->vm && s->estado == KS_SIRVIENDO) {
            continue;   // su hilo la atiende
        } else if (s->vm) {
            VmTaskInfo info;
            if (!vm_scheduler_info(s->vm, &info)) continue;
            if (info.state != VM_TASK_HALTED) {
                pthread_mutex_lock(&D.lock);
                s->estado = info.state == VM_TASK_WAITING ? KS_ESPERANDO : KS_EJECUTANDO;
                pthread_mutex_unlock(&D.lock);
                continue;
            }
            pthread_mutex_lock(&D.lock);
            bool sirve = s->modulo.declara.module && !s->hubo_error;
            pthread_mutex_unlock(&D.lock);
            if (sirve) {
                kmodulo_servir(s);
                if (s->estado == KS_SIRVIENDO) continue;
            }
            detener_vm(s);
            pthread_mutex_lock(&D.lock);
            bool fallo = s->hubo_error;
            s->estado = fallo ? KS_ERROR : KS_TERMINADO;
            if (fallo && s->reinicios < REINICIOS_MAX)
                s->proximo_reinicio = ahora + (1 << s->reinicios);
            int reinicios = s->reinicios;
            pthread_mutex_unlock(&D.lock);
            if (fallo) {
                if (reinicios < REINICIOS_MAX) LOG_WARN("%s: failed; restarting in %d s", s->nombre, 1 << reinicios);
                else LOG_ERROR("%s: failed %d times; not restarting again", s->nombre, reinicios + 1);
            } else {
                LOG_INFO("%s: finished", s->nombre);
            }
        } else if (s->proximo_reinicio && s->proximo_reinicio <= ahora) {
            pthread_mutex_lock(&D.lock);
            s->reinicios++;
            s->proximo_reinicio = 0;
            pthread_mutex_unlock(&D.lock);
            cargar(s->nombre, true);
        }
    }
}

void kscripts_detener_todos(void) {
    while (D.n_scripts > 0) {
        KScript* s = D.scripts[D.n_scripts - 1];
        detener_vm(s);
        pthread_mutex_lock(&D.lock);
        D.n_scripts--;
        pthread_mutex_unlock(&D.lock);
        kregistro_liberar(&s->registro);
        kmodulo_destruir(&s->modulo);
        free(s);
    }
    free(D.scripts);
    D.scripts = NULL;
    kseries_liberar();
}

// El script instalado NOMBRE, o NULL con el error en err.
static KScript* instalado(const char* nombre, char* err, size_t err_size) {
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(nombre);
    pthread_mutex_unlock(&D.lock);
    if (!s) ERR("no script named \"%s\" is installed", nombre);
    return s;
}

const char* kscript_recargar(const char* nombre, char* err, size_t err_size) {
    KScript* s = instalado(nombre, err, err_size);
    if (!s) return "not_found";
    cargar(nombre, false);
    pthread_mutex_lock(&D.lock);
    KScriptEstado estado = s->estado;
    if (estado == KS_TOKEN_NO_VALIDO) ERR("the token of \"%s\" is not valid: %s", nombre, s->motivo);
    pthread_mutex_unlock(&D.lock);
    if (estado == KS_TOKEN_NO_VALIDO) return "invalid_token";
    if (estado != KS_APP) return NULL;
    ERR("\"%s\" is an app, it does not run in the daemon: open it with  kintsugictl run %s", nombre, nombre);
    return "not_startable";
}

const char* kscript_detener(const char* nombre, char* err, size_t err_size) {
    KScript* s = instalado(nombre, err, err_size);
    if (!s) return "not_found";
    detener_vm(s);
    pthread_mutex_lock(&D.lock);
    if (s->estado != KS_TOKEN_NO_VALIDO && s->estado != KS_APP) s->estado = KS_DETENIDO;
    s->proximo_reinicio = 0;
    pthread_mutex_unlock(&D.lock);
    LOG_INFO("%s: stopped", nombre);
    return NULL;
}

// ============================================================================
// JSON de estado y permisos
// ============================================================================

static void script_json(JsonBuf* b, KScript* s) {
    json_buf_puts(b, "{\"name\":");
    json_put_string(b, s->nombre);
    json_buf_puts(b, ",\"state\":");
    json_put_string(b, kscript_estado_texto(s->estado));
    json_buf_printf(b, ",\"restarts\":%d", s->reinicios);
    if (s->vm) {
        VmTaskInfo info;
        json_buf_printf(b, ",\"uptime_s\":%lld", (long long)(time(NULL) - s->inicio));
        if (vm_scheduler_info(s->vm, &info)) {
            json_buf_printf(b, ",\"instructions\":%llu,\"cpu_ms\":", (unsigned long long)info.instructions);
            json_put_number(b, (double)(long long)info.cpu_ms);
        }
    }
    const char* ultima = kregistro_ultima(&s->registro);
    if (ultima) {
        json_buf_puts(b, ",\"last_line\":");
        json_put_string(b, ultima);
    }
    if (s->ultimo_error[0] && (s->estado == KS_ERROR || s->hubo_error)) {
        json_buf_puts(b, ",\"error\":");
        json_put_string(b, s->ultimo_error);
    }
    if (s->motivo[0]) {
        json_buf_puts(b, ",\"reason\":");
        json_put_string(b, s->motivo);
    }
    if (s->modulo.declara.app) json_buf_puts(b, ",\"app\":true");
    if (s->proximo_reinicio) json_buf_printf(b, ",\"restart_in_s\":%lld", (long long)(s->proximo_reinicio - time(NULL)));
    if (s->modulo.declara.module) {
        json_buf_puts(b, ",\"module\":true");
        kmodulo_exports_json(b, &s->modulo);
    }
    json_buf_puts(b, "}");
}

void kscripts_estado_json(JsonBuf* b) {
    pthread_mutex_lock(&D.lock);
    json_buf_puts(b, "[");
    for (size_t i = 0; i < D.n_scripts; i++) {
        if (i) json_buf_puts(b, ",");
        script_json(b, D.scripts[i]);
    }
    json_buf_puts(b, "]");
    pthread_mutex_unlock(&D.lock);
}

void kscripts_permisos_json(JsonBuf* b) {
    pthread_mutex_lock(&D.lock);
    json_buf_puts(b, "[");
    for (size_t i = 0; i < D.n_scripts; i++) {
        KScript* s = D.scripts[i];
        if (i) json_buf_puts(b, ",");
        json_buf_puts(b, "{\"name\":");
        json_put_string(b, s->nombre);
        json_buf_printf(b, ",\"token\":\"%s\"", s->token_ok ? "valid" : "invalid");
        if (s->motivo[0]) {
            json_buf_puts(b, ",\"reason\":");
            json_put_string(b, s->motivo);
        }
        if (s->token_ok) {
            json_buf_puts(b, ",\"by\":");
            json_put_string(b, s->token.por);
            json_buf_puts(b, ",\"installed\":");
            json_put_string(b, s->token.instalado);
            json_buf_printf(b, ",\"serial\":%lld,\"permissions\":", (long long)s->token.serie);
            kpermisos_json(b, s->token.permisos, s->token.n_permisos);
        }
        json_buf_puts(b, "}");
    }
    json_buf_puts(b, "]");
    pthread_mutex_unlock(&D.lock);
}
