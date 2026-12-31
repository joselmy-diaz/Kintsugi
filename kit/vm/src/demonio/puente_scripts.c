// Lo que el plugin `daemon` hace por un script instalado (kdemonio_local): el
// estado global, los otros scripts y los módulos, con los permisos de su token.
#define _GNU_SOURCE
#include "puente_interno.h"
#include "demonio/estado_global.h"
#include "demonio/sistema.h"
#include "logging.h"
#include <string.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

bool kpuente_copiar(struct VM* vm, Copia* c) {
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_de_vm(vm);
    if (s) {
        snprintf(c->nombre, sizeof c->nombre, "%s", s->nombre);
        c->n = s->token.n_permisos;
        memcpy(c->permisos, s->token.permisos, c->n * sizeof *c->permisos);
        c->script = s;
        c->quien = s->modulo.quien;
    }
    pthread_mutex_unlock(&D.lock);
    return s != NULL;
}

static bool local_es_script(struct VM* vm) {
    pthread_mutex_lock(&D.lock);
    bool es = kscript_de_vm(vm) != NULL;
    pthread_mutex_unlock(&D.lock);
    return es;
}

static bool espacio_propio(const char* nombre, const char* clave) {
    size_t n = strlen(nombre);
    return strncmp(clave, nombre, n) == 0 && clave[n] == '.';
}

static bool permitido(const Copia* c, const char* permiso, const char* verbo, const char* clave,
                      char* err, size_t err_size) {
    if (!kclave_valida(clave)) {
        ERR("invalid key: \"%s\" (letters, digits, '.', '_' and '-')", clave);
        return false;
    }
    if (espacio_propio(c->nombre, clave) || kpermiso_cubre(c->permisos, c->n, permiso, clave)) return true;
    ERR("%s has no permission to %s \"%s\". Add  !# permission %s \"%s\"  and install it again.",
        c->nombre, verbo, clave, permiso, clave);
    LOG_WARN("%s: denied %s %s", c->nombre, permiso, clave);
    return false;
}

void kpuente_persona(const Copia* c, char* out, size_t size) {
    if (c->quien) kquien_texto(kquien_primero(c->quien), out, size);
    else snprintf(out, size, "script.%s", c->nombre);
}

bool kpuente_pueden(const Copia* c, const char* permiso, const char* objetivo, const char* que,
                    char* err, size_t err_size) {
    char alcance[KALCANCE_MAX + 8] = "";
    if (objetivo) snprintf(alcance, sizeof alcance, " \"%.120s\"", objetivo);
    char quien[KNOMBRE_MAX + 16];
    kpuente_persona(c, quien, sizeof quien);
    if (!kpermiso_cubre(c->permisos, c->n, permiso, objetivo)) {
        ERR("%s has no permission %s. Add  !# permission %s%s  and install it again.", c->nombre, que, permiso, alcance);
        if (kauditar(quien, c->nombre, permiso, objetivo ? objetivo : "", false, "the script has no permission"))
            LOG_WARN("%s: denied %s%s", c->nombre, permiso, alcance);
        return false;
    }
    const KQuien* falta = kquien_sin_permiso(c->quien, permiso, objetivo);
    if (!falta) return true;
    ERR("%s has no permission %s (it needs %s%s)", falta->nombre, que, permiso, alcance);
    if (kauditar(quien, c->nombre, permiso, objetivo ? objetivo : "", false, "no permission"))
        LOG_WARN("%s: denied %s%s to %s", c->nombre, permiso, alcance, falta->nombre);
    return false;
}

#define SIN_SCRIPT() do { ERR("this VM is not a daemon script"); return -1; } while (0)

static int local_leer(struct VM* vm, const char* clave, char** json, uint64_t* version,
                        char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) SIN_SCRIPT();
    if (!permitido(&c, "state.read", "read", clave, err, err_size)) return -1;
    return keg_leer(clave, json, version) == KEG_OK ? 0 : 1;
}

static int local_escribir(struct VM* vm, const char* clave, const char* json, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) SIN_SCRIPT();
    if (!permitido(&c, "state.write", "write", clave, err, err_size)) return -1;
    return keg_escribir(clave, json, c.nombre, err, err_size) == KEG_OK ? 0 : -1;
}

static int local_borrar(struct VM* vm, const char* clave, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) SIN_SCRIPT();
    if (!permitido(&c, "state.delete", "delete", clave, err, err_size)) return -1;
    keg_borrar(clave);
    return 0;
}

static uint64_t local_version_clave(const char* clave) {
    return keg_version(clave);
}

static char* local_valor_clave(const char* clave) {
    char* json = NULL;
    keg_leer(clave, &json, NULL);
    return json;
}

// ¿Esperaría `quien` a sí mismo llamando a `modulo`? Sigue la cadena de
// llamadas en curso (modulo espera a X, X espera a Y...). Con D.lock. Si hay
// círculo, deja la cadena en `camino` ("a → b → a").
static bool hay_circulo(const char* quien, const char* modulo, char* camino, size_t size) {
    snprintf(camino, size, "%s → %s", quien, modulo);
    const char* actual = modulo;
    for (int i = 0; i < 64; i++) {
        if (strcmp(actual, quien) == 0) return true;
        KScript* s = kscript_buscar(actual);
        if (!s || !s->llamando_a[0]) return false;
        actual = s->llamando_a;
        size_t len = strlen(camino);
        snprintf(camino + len, size - len, " → %s", actual);
    }
    return false;
}

static void marcar_llamada(const char* quien, const char* modulo) {
    KScript* s = kscript_buscar(quien);
    if (s) snprintf(s->llamando_a, sizeof s->llamando_a, "%s", modulo ? modulo : "");
}

static int local_modulo(struct VM* vm, const char* modulo, const char* variable, const char* funcion,
                          const char* args_json, char** json, char* codigo, size_t codigo_size,
                          char* err, size_t err_size) {
    if (codigo && codigo_size) codigo[0] = '\0';
    Copia c;
    if (!kpuente_copiar(vm, &c)) SIN_SCRIPT();
    if (!modulo || !knombre_valido(modulo)) {
        ERR("invalid module name");
        return -1;
    }
    if (!kpermiso_cubre(c.permisos, c.n, "modules.use", modulo)) {
        if (codigo && codigo_size) snprintf(codigo, codigo_size, "no_permission");
        ERR("%s has no permission to use the module \"%s\". Add  !# permission modules.use \"%s\"  and install it again.",
            c.nombre, modulo, modulo);
        return -1;
    }
    if (strcmp(c.nombre, modulo) == 0) {
        ERR("a module cannot call itself through the daemon");
        return -1;
    }
    KLlamada* ll = kllamada_nueva(funcion ? KLL_LLAMAR : KLL_LEER, modulo, funcion ? funcion : variable, args_json);
    if (!ll) {
        ERR("out of memory");
        return -1;
    }
    if (funcion && !(ll->quien = kquien_nuevo(KQUIEN_SCRIPT, c.nombre, false, c.permisos, c.n, c.quien))) {
        kllamada_soltar(ll);
        ERR("out of memory");
        return -1;
    }
    atomic_fetch_add(&ll->refs, 1);   // una para el módulo, otra para esperar
    pthread_mutex_lock(&D.lock);
    char camino[512];
    if (hay_circulo(c.nombre, modulo, camino, sizeof camino)) {
        pthread_mutex_unlock(&D.lock);
        kllamada_soltar(ll);
        kllamada_soltar(ll);
        if (codigo && codigo_size) snprintf(codigo, codigo_size, "cycle");
        ERR("%s: the call would wait for itself", camino);
        return -1;
    }
    bool en_cola = kmodulo_encolar(ll);
    if (en_cola) marcar_llamada(c.nombre, modulo);
    pthread_mutex_unlock(&D.lock);
    if (en_cola) {
        // A ratos cortos: si paran a quien llama, no se queda aquí (el hilo principal lo espera).
        long long limite = kahora_ms() + KMODULO_LIMITE_MS + 2000;
        bool cortada = false;
        pthread_mutex_lock(&ll->mx);
        while (!ll->hecha && kahora_ms() < limite && !(cortada = atomic_load(&c.script->modulo.cortar))) {
            struct timespec fin;
            clock_gettime(CLOCK_REALTIME, &fin);
            fin.tv_nsec += 50 * 1000000L;
            if (fin.tv_nsec >= 1000000000L) {
                fin.tv_sec++;
                fin.tv_nsec -= 1000000000L;
            }
            pthread_cond_timedwait(&ll->cv, &ll->mx, &fin);
        }
        bool hecha = ll->hecha;
        pthread_mutex_unlock(&ll->mx);
        pthread_mutex_lock(&D.lock);
        marcar_llamada(c.nombre, NULL);
        pthread_mutex_unlock(&D.lock);
        if (!hecha) {
            kllamada_soltar(ll);
            if (codigo && codigo_size) snprintf(codigo, codigo_size, "%s", cortada ? "not_running" : "timeout");
            if (cortada) ERR("%s stopped while the module \"%s\" was answering", c.nombre, modulo);
            else ERR("the module \"%s\" did not answer in time", modulo);
            return -1;
        }
    } else {
        kllamada_soltar(ll);   // la del módulo: no llegó a la cola
    }
    int r = -1;
    if (ll->ok) {
        *json = ll->valor_json;
        ll->valor_json = NULL;
        r = 0;
    } else {
        if (codigo && codigo_size) snprintf(codigo, codigo_size, "%s", ll->codigo);
        ERR("%s", ll->error);
    }
    kllamada_soltar(ll);
    return r;
}

static char* local_modulos(struct VM* vm, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) {
        ERR("this VM is not a daemon script");
        return NULL;
    }
    JsonBuf b;
    json_buf_init(&b);
    kmodulos_json(&b, NULL, NULL);
    return json_buf_take(&b);
}

static bool puede_ver(struct VM* vm, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) {
        ERR("this VM is not a daemon script");
        return false;
    }
    return kpuente_pueden(&c, "scripts.view", NULL, "to see the other scripts", err, err_size);
}

static char* local_registro(struct VM* vm, const char* nombre, size_t n, char* err, size_t err_size) {
    if (!puede_ver(vm, err, err_size)) return NULL;
    JsonBuf b;
    json_buf_init(&b);
    pthread_mutex_lock(&D.lock);
    KScript* s = strcmp(nombre, "daemon") == 0 ? NULL : kscript_buscar(nombre);
    bool hay = s || strcmp(nombre, "daemon") == 0;
    if (hay) kregistro_json(s ? &s->registro : &D.registro, n == 0 || n > KREG_LINEAS ? KREG_LINEAS : n, &b);
    pthread_mutex_unlock(&D.lock);
    if (hay) return json_buf_take(&b);
    json_buf_free(&b);
    ERR("there is no installed script called \"%s\"", nombre);
    return NULL;
}

static char* local_permisos(struct VM* vm, char* err, size_t err_size) {
    if (!puede_ver(vm, err, err_size)) return NULL;
    JsonBuf b;
    json_buf_init(&b);
    kscripts_permisos_json(&b);
    return json_buf_take(&b);
}

static int local_controlar(struct VM* vm, const char* orden, const char* nombre, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) SIN_SCRIPT();
    if (!knombre_valido(nombre)) {
        ERR("invalid script name");
        return -1;
    }
    char que[KNOMBRE_MAX + 24], persona[KNOMBRE_MAX + 16];
    snprintf(que, sizeof que, "to %s \"%s\"", orden, nombre);
    if (!kpuente_pueden(&c, "scripts.control", nombre, que, err, err_size)) return -1;
    kpuente_persona(&c, persona, sizeof persona);
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(nombre);
    bool es_app = s && s->estado == KS_APP;
    unsigned long long entregadas = atomic_load(&c.script->modulo.entregadas);
    pthread_mutex_unlock(&D.lock);
    if (!s || es_app) {
        if (s) ERR("\"%s\" is an app, it does not run in the daemon", nombre);
        else ERR("no script named \"%s\" is installed", nombre);
        return -1;
    }
    if (kencargo_dejar(c.nombre, persona, entregadas, strcmp(orden, "stop") == 0, nombre)) return 0;
    ERR("the daemon has too many orders waiting");
    return -1;
}

static char* local_scripts(struct VM* vm, char* err, size_t err_size) {
    if (!puede_ver(vm, err, err_size)) return NULL;
    JsonBuf b;
    json_buf_init(&b);
    kscripts_estado_json(&b);
    return json_buf_take(&b);
}

static char* local_sistema(struct VM* vm, const char* que, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) {
        ERR("this VM is not a daemon script");
        return NULL;
    }
    if (!kpuente_pueden(&c, "system.view", NULL, "to see how this computer is", err, err_size)) return NULL;
    JsonBuf b;
    json_buf_init(&b);
    if (ksistema_json(que, "", &b, err, err_size)) return json_buf_take(&b);
    json_buf_free(&b);
    return NULL;
}

static char* local_pantalla(struct VM* vm, const char* op, const char* app, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) {
        ERR("this VM is not a daemon script");
        return NULL;
    }
    char que[KNOMBRE_MAX + 40], quien[KNOMBRE_MAX + 16], motivo[400] = "";
    snprintf(que, sizeof que, "to use the screen for \"%s\"", app);
    if (!kpuente_pueden(&c, "screen.show", app, que, err, err_size)) return NULL;
    JsonBuf b;
    json_buf_init(&b);
    if (strcmp(op, "status") == 0) {
        kpantalla_json(app, &b);
        return json_buf_take(&b);
    }
    bool mostrar = strcmp(op, "show") == 0, ok = true;
    if (mostrar) {
        pthread_mutex_lock(&D.lock);
        KScript* s = kscript_buscar(app);
        ok = s && s->token_ok && s->estado == KS_APP;
        pthread_mutex_unlock(&D.lock);
        if (!ok) snprintf(motivo, sizeof motivo, "there is no installed app called \"%s\" on that computer", app);
    }
    ok = ok && kpantalla_cambiar(mostrar, app, motivo, sizeof motivo);
    kpuente_persona(&c, quien, sizeof quien);
    kauditar(quien, c.nombre, mostrar ? "screen.show" : "screen.clear", app, ok, motivo);
    if (ok) {
        json_buf_puts(&b, "{\"ok\":true}");
    } else {
        json_buf_puts(&b, "{\"ok\":false,\"error\":");
        json_put_string(&b, motivo);
        json_buf_puts(&b, "}");
    }
    return json_buf_take(&b);
}

static char* local_quien(struct VM* vm) {
    Copia c;
    if (!kpuente_copiar(vm, &c) || !c.quien) return NULL;
    JsonBuf b;
    json_buf_init(&b);
    kquien_json(&b, kquien_primero(c.quien));
    return json_buf_take(&b);
}

static int local_permitido(struct VM* vm, const char* permiso, const char* objetivo, char* err, size_t err_size) {
    Copia c;
    if (!kpuente_copiar(vm, &c)) SIN_SCRIPT();
    if (!kpermiso_valido(permiso, "", NULL, 0) && !kpermiso_valido(permiso, "*", err, err_size)) return -1;
    bool suyo = kpermiso_cubre(c.permisos, c.n, permiso, objetivo) ||
                (strncmp(permiso, "state.", 6) == 0 && objetivo && espacio_propio(c.nombre, objetivo));
    return suyo && !kquien_sin_permiso(c.quien, permiso, objetivo);
}

// Lo que el plugin `daemon` llama a través de la biblioteca (demonio/demonio.h).
const KDemonioLocal kdemonio_local = {
    .es_script      = local_es_script,
    .leer           = local_leer,
    .escribir       = local_escribir,
    .borrar         = local_borrar,
    .version_clave  = local_version_clave,
    .valor_clave    = local_valor_clave,
    .scripts        = local_scripts,
    .registro       = local_registro,
    .permisos       = local_permisos,
    .controlar      = local_controlar,
    .modulos        = local_modulos,
    .quien          = local_quien,
    .permitido      = local_permitido,
    .archivos       = kpuente_archivos,
    .sistema        = local_sistema,
    .pantalla       = local_pantalla,
    .modulo         = local_modulo,
};
