// Módulos del demonio (docs/implementation/modulos-vm.md).
//
// Un script instalado con `!# module` no se libera al terminar su código:
// su VM queda en memoria con sus variables y un hilo propio atiende, de una
// en una, las peticiones de otros scripts: leer una variable exportada o
// llamar a una función exportada. Los datos solo cambian a través de esas
// funciones; no hay ninguna petición para asignarlos desde fuera.
//
// Los datos exportados se guardan en state/modules/NOMBRE.kbc: cada variable
// con su valor (ver «Formato»). Al volver a arrancar, el módulo ejecuta su
// código y después recupera de ahí sus variables. Se escribe después de cada
// llamada que las cambia.
//
// Leer una variable exportada no pasa por la cola: tras cada llamada el hilo
// del módulo publica el JSON de sus variables (la vista) y kmodulo_encolar
// responde con él al momento, aunque el módulo esté en una llamada larga. La
// vista se publica antes de responder a la llamada, así que quien llama y
// después lee ve lo nuevo.
#define _GNU_SOURCE
#include "interno.h"
#include "demonio/cliente.h"
#include "VMInstruction.h"
#include "bytecode.h"
#include "scheduler.h"
#include "vm_output.h"
#include "logging.h"
#include "waiter.h"
#include <time.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool exportado(const KModulo* m, const char* nombre) {
    for (size_t i = 0; i < m->declara.n_exports; i++)
        if (strcmp(m->declara.exports[i], nombre) == 0) return true;
    return false;
}

void kmodulo_iniciar(KModulo* m) {
    pthread_mutex_init(&m->mx, NULL);
    pthread_cond_init(&m->cv, NULL);
}

static void vista_vaciar(KModulo* m) {
    for (size_t i = 0; i < m->n_vista; i++) free(m->vista[i].json);
    m->n_vista = 0;
}

void kmodulo_destruir(KModulo* m) {
    free(m->datos_json);
    m->datos_json = NULL;
    vista_vaciar(m);
    pthread_mutex_destroy(&m->mx);
    pthread_cond_destroy(&m->cv);
}

// ============================================================================
// Peticiones
// ============================================================================

KLlamada* kllamada_nueva(KLlamadaTipo tipo, const char* modulo, const char* nombre, const char* args_json) {
    KLlamada* ll = calloc(1, sizeof *ll);
    if (!ll) return NULL;
    ll->tipo = tipo;
    snprintf(ll->modulo, sizeof ll->modulo, "%s", modulo ? modulo : "");
    snprintf(ll->nombre, sizeof ll->nombre, "%s", nombre ? nombre : "");
    ll->args_json = args_json ? strdup(args_json) : NULL;
    pthread_mutex_init(&ll->mx, NULL);
    pthread_cond_init(&ll->cv, NULL);
    atomic_init(&ll->refs, 1);
    return ll;
}

void kllamada_soltar(KLlamada* ll) {
    if (!ll || atomic_fetch_sub(&ll->refs, 1) != 1) return;
    free(ll->args_json);
    free(ll->valor_json);
    kquien_soltar(ll->quien);
    pthread_mutex_destroy(&ll->mx);
    pthread_cond_destroy(&ll->cv);
    free(ll);
}

static void fallo(KLlamada* ll, const char* codigo, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static void fallo(KLlamada* ll, const char* codigo, const char* fmt, ...) {
    ll->ok = false;
    snprintf(ll->codigo, sizeof ll->codigo, "%s", codigo);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ll->error, sizeof ll->error, fmt, ap);
    va_end(ap);
}

// Respuestas para las conexiones: las recoge el hilo principal.
static pthread_mutex_t g_hechas_mx = PTHREAD_MUTEX_INITIALIZER;
static KLlamada* g_hechas = NULL;
static KLlamada* g_hechas_fin = NULL;

KLlamada* kmodulos_hechas_tomar(void) {
    pthread_mutex_lock(&g_hechas_mx);
    KLlamada* ll = g_hechas;
    if (ll) {
        g_hechas = ll->sig;
        if (!g_hechas) g_hechas_fin = NULL;
        ll->sig = NULL;
    }
    pthread_mutex_unlock(&g_hechas_mx);
    return ll;
}

// La petición ya tiene su resultado: a la conexión o a quien espera.
static void entregar(KLlamada* ll) {
    if (ll->conexion) {
        ll->hecha = true;
        pthread_mutex_lock(&g_hechas_mx);
        ll->sig = NULL;
        if (g_hechas_fin) g_hechas_fin->sig = ll;
        else g_hechas = ll;
        g_hechas_fin = ll;
        pthread_mutex_unlock(&g_hechas_mx);
        kdemonio_avisar();
        return;
    }
    pthread_mutex_lock(&ll->mx);
    ll->hecha = true;
    pthread_cond_signal(&ll->cv);
    pthread_mutex_unlock(&ll->mx);
    kllamada_soltar(ll);
}

bool kmodulo_encolar(KLlamada* ll) {
    KScript* s = kscript_buscar(ll->modulo);
    if (!s) {
        fallo(ll, "not_found", "no script named \"%s\" is installed", ll->modulo);
        return false;
    }
    KModulo* m = &s->modulo;
    bool memoria = ll->tipo == KLL_MEM_LEER || ll->tipo == KLL_MEM_PONER;
    if (!m->declara.module && !memoria) {
        fallo(ll, "not_module", "\"%s\" is not a module (it needs !# module)", ll->modulo);
        return false;
    }
    pthread_mutex_lock(&m->mx);
    if (!m->sirviendo) {
        pthread_mutex_unlock(&m->mx);
        fallo(ll, "not_running", "the module \"%s\" is not serving (state: %s)", ll->modulo,
              kscript_estado_texto(s->estado));
        return false;
    }
    // Una variable: con la vista, sin esperar a lo que haya en la cola.
    if (ll->tipo == KLL_LEER) {
        for (size_t i = 0; i < m->n_vista; i++) {
            if (strcmp(m->vista[i].nombre, ll->nombre) != 0) continue;
            ll->valor_json = strdup(m->vista[i].json);
            if (!ll->valor_json) break;
            pthread_mutex_unlock(&m->mx);
            ll->ok = true;
            if (!ll->sin_contar) atomic_fetch_add(&m->llamadas, 1);
            entregar(ll);
            return true;
        }
    }
    if (m->en_cola >= KMODULO_COLA_MAX) {
        pthread_mutex_unlock(&m->mx);
        fallo(ll, "busy", "the module \"%s\" has too many pending calls", ll->modulo);
        return false;
    }
    ll->sig = NULL;
    if (m->cola_fin) m->cola_fin->sig = ll;
    else m->cola = ll;
    m->cola_fin = ll;
    m->en_cola++;
    pthread_cond_signal(&m->cv);
    pthread_mutex_unlock(&m->mx);
    return true;
}

// --- la memoria de un script (memoria.c) ---

static void con_vm(VM* vm, void* ud) {
    kmemoria_atender(vm, ud);
}

bool kmodulos_pedir_memoria(KLlamada* ll) {
    pthread_mutex_lock(&D.lock);
    KScript* s = kscript_buscar(ll->modulo);
    VM* vm = s ? s->vm : NULL;
    bool sirve = false;
    if (s) {
        pthread_mutex_lock(&s->modulo.mx);
        sirve = s->modulo.sirviendo;
        pthread_mutex_unlock(&s->modulo.mx);
    }
    if (s && sirve) {
        // Un módulo: su hilo atiende la petición (kmodulo_encolar no mira
        // los exportados para KLL_MEM_*).
        bool en_cola = kmodulo_encolar(ll);
        pthread_mutex_unlock(&D.lock);
        return !en_cola;   // en cola: la respuesta llega después
    }
    pthread_mutex_unlock(&D.lock);
    if (!s) {
        fallo(ll, "not_found", "no script named \"%s\" is installed", ll->modulo);
        return true;
    }
    if (!vm) {
        fallo(ll, "not_running", "the script is not running");
        return true;
    }
    // Sin D.lock: el worker que ejecuta la VM puede necesitarlo para acabar
    // su cuanto. La VM no se libera mientras: solo este hilo la libera.
    int r = vm_scheduler_with(vm, KMEMORIA_ESPERA_MS, con_vm, ll);
    if (r == 0) fallo(ll, "not_running", "the script is not running");
    else if (r < 0) fallo(ll, "busy", "the script did not stop between two steps (it is inside a call that blocks); try again");
    return true;
}

// ============================================================================
// Lista de módulos
// ============================================================================

void kmodulos_json(JsonBuf* b, bool (*incluir)(const char* modulo, void* ud), void* ud) {
    json_buf_printf(b, "{\"version\":%d,\"ok\":true,\"modules\":[", KPROTOCOLO_VERSION);
    pthread_mutex_lock(&D.lock);
    bool primero = true;
    for (size_t i = 0; i < D.n_scripts; i++) {
        KScript* s = D.scripts[i];
        if (!s->modulo.declara.module || (incluir && !incluir(s->nombre, ud))) continue;
        if (!primero) json_buf_puts(b, ",");
        primero = false;
        json_buf_puts(b, "{\"name\":");
        json_put_string(b, s->nombre);
        json_buf_puts(b, ",\"state\":");
        json_put_string(b, kscript_estado_texto(s->estado));
        kmodulo_exports_json(b, &s->modulo);
        // sha256 del .pz instalado: el cliente avisa si el del proyecto cambió.
        json_buf_puts(b, ",\"sha256\":");
        json_put_string(b, s->token.sha256_pz);
        json_buf_puts(b, "}");
    }
    pthread_mutex_unlock(&D.lock);
    json_buf_puts(b, "]}");
}

void kmodulo_exports_json(JsonBuf* b, const KModulo* m) {
    json_buf_puts(b, ",\"exports\":[");
    for (size_t i = 0; i < m->declara.n_exports; i++) {
        if (i) json_buf_puts(b, ",");
        json_put_string(b, m->declara.exports[i]);
    }
    json_buf_printf(b, "],\"calls\":%llu", (unsigned long long)atomic_load(&m->llamadas));
}

// ============================================================================
// Datos del módulo: JSON (para saber si cambiaron) y .kbc (para guardarlos)
//
// Formato: "KINT", un número de versión, una cabecera ({count}: cuántas
// variables hay; los archivos viejos no lo dicen) y, por cada variable,
// OP_PUSH_OBJ valor OP_STORE_VAR nombre. Es bytecode que no se
// ejecuta, solo se lee; y no se mira su versión: esos dos opcodes y los
// valores de DataCore son iguales en todas. Así un cambio de
// BYTECODE_VERSION no deja sin datos a ningún módulo.
// ============================================================================

static bool es_funcion(KValue v) {
    uint8_t t = kv_type(v);
    return t == TYPE_USER_FUNCTION || t == TYPE_FUNCTION;
}

// Las exportadas están en las globales de la VM (OP_FUNCTIONS).
static KValue buscar_funcion(VM* vm, const char* nombre) {
    KValue v = vm_global_get(vm, nombre);
    return kv_type(v) == TYPE_USER_FUNCTION ? v : KV_NULL;
}

// El JSON de los datos exportados; y publica la vista (lo que se lee sin la cola).
static char* datos_json(KModulo* m, VM* vm) {
    JsonBuf b;
    json_buf_init(&b);
    json_buf_puts(&b, "{");
    bool primero = true;
    size_t n = 0;
    char* valores[KDIRECTIVES_EXPORTS_MAX];
    size_t indices[KDIRECTIVES_EXPORTS_MAX];
    for (size_t i = 0; i < m->declara.n_exports; i++) {
        KValue v = vm_global_get(vm, m->declara.exports[i]);
        if (es_funcion(v)) continue;
        if (!primero) json_buf_puts(&b, ",");
        primero = false;
        json_put_string(&b, m->declara.exports[i]);
        json_buf_puts(&b, ":");
        size_t desde = b.len;
        json_write(&b, v);
        size_t largo = b.len - desde;
        // Lo muy grande sigue por la cola, que responde el error de siempre.
        if (largo > KMODULO_VALOR_MAX || !b.data) continue;
        char* copia = malloc(largo + 1);
        if (!copia) continue;
        memcpy(copia, b.data + desde, largo);
        copia[largo] = '\0';
        valores[n] = copia;
        indices[n] = i;
        n++;
    }
    json_buf_puts(&b, "}");
    pthread_mutex_lock(&m->mx);
    vista_vaciar(m);
    for (size_t k = 0; k < n; k++) {
        snprintf(m->vista[k].nombre, sizeof m->vista[k].nombre, "%s", m->declara.exports[indices[k]]);
        m->vista[k].json = valores[k];
    }
    m->n_vista = n;
    pthread_mutex_unlock(&m->mx);
    return json_buf_take(&b);
}

static void ruta_datos(const char* nombre, char* out, size_t size) {
    snprintf(out, size, "%s/modules/%s.kbc", D.op.rutas.estado, nombre);
}

static bool guardar_datos(const char* nombre, const KModulo* m, VM* vm) {
    KValue vars_obj = dc_buffer_new(1024), out_obj = dc_buffer_new(1024);
    DcBuffer *vars = dc_buffer_ptr(vars_obj), *out = dc_buffer_ptr(out_obj);
    if (!vars || !out) {
        dc_release(vars_obj);
        dc_release(out_obj);
        return false;
    }
    const uint32_t inicio[2] = { KINTSUGI_MAGIC, BYTECODE_VERSION };
    const uint8_t poner = OP_PUSH_OBJ, guardar = OP_STORE_VAR;
    int64_t cuantas = 0;
    for (size_t i = 0; i < m->declara.n_exports; i++) {
        KValue v = vm_global_get(vm, m->declara.exports[i]);
        if (es_funcion(v)) continue;
        size_t antes = vars->head;
        dcb_write(vars, &poner, 1);
        if (!dc_serialize(vars, v)) {
            vars->head = antes;   // no se puede guardar (se queda fuera)
            LOG_WARN("%s: %s cannot be saved (type %u)", nombre, m->declara.exports[i], kv_type(v));
            continue;
        }
        dcb_write(vars, &guardar, 1);
        KValue clave = dc_string_new(m->declara.exports[i]);
        dc_serialize(vars, clave);
        dc_release(clave);
        cuantas++;
    }
    KValue cabecera = dc_tree_new();
    dc_dict_put(cabecera, "count", kv_int(cuantas));
    dcb_write(out, inicio, sizeof inicio);
    dc_serialize(out, cabecera);
    dc_release(cabecera);
    dcb_write(out, vars->buffer, vars->head);
    dc_release(vars_obj);

    char dir[PATH_MAX + 16], ruta[PATH_MAX + 96], err[256];
    snprintf(dir, sizeof dir, "%s/modules", D.op.rutas.estado);
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        LOG_ERROR("%s: %s", dir, strerror(errno));
        dc_release(out_obj);
        return false;
    }
    ruta_datos(nombre, ruta, sizeof ruta);
    bool ok = kescribir_atomico(ruta, out->buffer, out->head, 0600, err, sizeof err);
    if (!ok) LOG_ERROR("%s: could not save the module data: %s", nombre, err);
    dc_release(out_obj);
    return ok;
}

static void guardar_si_cambio(KScript* s, VM* vm) {
    KModulo* m = &s->modulo;
    char* j = datos_json(m, vm);
    if (!j) return;
    if (m->datos_json && strcmp(j, m->datos_json) == 0) {
        free(j);
        return;
    }
    if (m->sin_guardar || guardar_datos(s->nombre, m, vm)) {
        free(m->datos_json);
        m->datos_json = j;
    } else {
        free(j);
    }
}

// Aparta los datos que no se pueden leer, para no guardar encima de ellos.
// false: siguen en su sitio, y el módulo no debe guardar.
static bool apartar_datos(const char* nombre, const char* ruta) {
    char copia[PATH_MAX + 128];
    snprintf(copia, sizeof copia, "%s.corrupt-%lld", ruta, (long long)time(NULL));
    if (rename(ruta, copia) == 0) {
        LOG_ERROR("%s: could not read its saved data; the file is kept in %s", nombre, copia);
        return true;
    }
    LOG_ERROR("%s: could not read its saved data nor set %s aside (%s); changes will NOT be saved",
              nombre, ruta, strerror(errno));
    return false;
}

// Lee los datos guardados: [nombre, valor, nombre, valor...], o KV_NULL si el
// archivo está dañado (entero o en parte: no se recupera la mitad).
static KValue leer_datos(const char* ruta) {
    KValue in_obj = dc_buffer_new(1024);
    DcBuffer* in = dc_buffer_ptr(in_obj);
    uint32_t inicio[2];
    KValue cabecera = KV_NULL;
    bool ok = in && dc_buffer_read_file(in_obj, ruta) &&
              dcb_read(in, inicio, sizeof inicio) && inicio[0] == KINTSUGI_MAGIC &&
              dc_deserialize_any(in, &cabecera) && dc_is_dict(cabecera);
    KValue cuantas = ok ? dc_dict_get(cabecera, "count") : KV_NULL;   // prestada; un número
    int64_t espera = kv_is_number(cuantas) ? kv_to_int64(cuantas) : -1;
    dc_release(cabecera);
    KValue datos = dc_array_new(8);
    while (ok && in->tail < in->head) {
        uint8_t op;
        KValue valor = KV_NULL, clave = KV_NULL;
        ok = dcb_read(in, &op, 1) && op == OP_PUSH_OBJ && dc_deserialize_any(in, &valor) &&
             dcb_read(in, &op, 1) && op == OP_STORE_VAR && dc_deserialize_any(in, &clave) &&
             dc_is_string(clave);
        if (ok) {
            dc_array_push(datos, clave);
            dc_array_push(datos, valor);
        }
        dc_release(clave);
        dc_release(valor);
    }
    dc_release(in_obj);
    if (espera >= 0 && dc_array_len(datos) != 2 * espera) ok = false;   // cortado entre dos variables
    if (ok) return datos;
    dc_release(datos);
    return KV_NULL;
}

// Pone en la VM (que ya terminó su propio código) los datos guardados.
// false si no se pudieron leer ni apartar: no hay que guardar encima.
static bool aplicar_datos(const char* nombre, VM* vm) {
    char ruta[PATH_MAX + 96];
    ruta_datos(nombre, ruta, sizeof ruta);
    if (access(ruta, F_OK) != 0 && errno == ENOENT) return true;   // aún no guardó nada
    KValue datos = leer_datos(ruta);
    if (kv_is_null(datos)) return apartar_datos(nombre, ruta);
    uint32_t n = dc_array_len(datos);
    for (uint32_t i = 0; i < n; i += 2)
        vm_global_set(vm, dc_string_chars(dc_array_get(datos, i)), dc_array_get(datos, i + 1));
    dc_release(datos);
    LOG_INFO("%s: data restored (%u variables)", nombre, n / 2);
    return true;
}

void kmodulo_borrar_datos(const char* nombre) {
    char ruta[PATH_MAX + 96];
    ruta_datos(nombre, ruta, sizeof ruta);
    if (unlink(ruta) == 0) LOG_INFO("%s: saved module data deleted", nombre);
}

void kmodulo_avisar_datos(const char* nombre) {
    char ruta[PATH_MAX + 96];
    ruta_datos(nombre, ruta, sizeof ruta);
    if (access(ruta, F_OK) == 0)
        LOG_WARN("%s: removed with an invalid token; its saved module data was kept in %s", nombre, ruta);
}

// ============================================================================
// Hilo del módulo
// ============================================================================

// vm_call con un tiempo máximo: el bucle se corta al pasarse o si se para el
// módulo. Consume args.
static KValue llamar_con_limite(VM* vm, KValue fn, KValue* args, size_t argc, _Atomic bool* cortar,
                                bool* agotado) {
    *agotado = false;
    size_t saved_pc = vm->pc;
    size_t saved_tail = vm->bytecode->buffer->tail;
    bool saved_running = vm->running;
    size_t base_depth = vm->call_depth;
    size_t base_sp = vm->sp;
    KValue result = KV_NULL;
    // También para lo que se ejecuta dentro de una función nativa (un map).
    vm->deadline_ms = kahora_ms() + KMODULO_LIMITE_MS;
    if (vm_enter_user_function(vm, fn, args, argc, saved_pc)) {
        vm->running = true;
        // De 1024 en 1024 instrucciones: entre tandas se mira el límite.
        while (vm->running && vm->call_depth > base_depth) {
            if (!vm_execute_run(vm, 1024, SIZE_MAX, base_depth)) break;
            if (vm->call_depth > base_depth && (vm_must_stop(vm) || atomic_load(cortar))) {
                *agotado = true;
                break;
            }
        }
        // El plazo pudo pasar dentro de un map: lo que devuelva no vale.
        if (vm_must_stop(vm)) *agotado = true;
        while (vm->call_depth > base_depth) vm_leave_function(vm, KV_NULL);
        if (!*agotado && vm->sp > base_sp) result = vm_stack_pop(vm);
        while (vm->sp > base_sp) dc_release(vm_stack_pop(vm));
    }
    vm->deadline_ms = 0;
    // Un throw sin catch acaba esta llamada, no las siguientes: con él puesto, un map o un filter no llaman a nada.
    vm_error_reset(vm);
    vm->pc = saved_pc;
    vm->bytecode->buffer->tail = saved_tail;
    vm->running = saved_running;
    return result;
}

static void poner_valor(KLlamada* ll, KValue v, const char* modulo, const char* que) {
    JsonBuf b;
    json_buf_init(&b);
    json_write(&b, v);
    if (b.len > KMODULO_VALOR_MAX) {
        json_buf_free(&b);
        fallo(ll, "limit", "%s.%s: the value is too large (at most %u bytes)", modulo, que, KMODULO_VALOR_MAX);
        return;
    }
    ll->ok = true;
    ll->valor_json = json_buf_take(&b);
}

static void atender(KScript* s, VM* vm, KLlamada* ll) {
    KModulo* m = &s->modulo;
    if (kquien_caducado(ll->quien)) {
        fallo(ll, "no_permission", "%s.%s: the access of who called changed before it started", s->nombre, ll->nombre);
        return;
    }
    if (ll->tipo == KLL_MEM_LEER || ll->tipo == KLL_MEM_PONER) {
        kmemoria_atender(vm, ll);
        if (ll->tipo == KLL_MEM_PONER && ll->ok) guardar_si_cambio(s, vm);
        return;
    }
    if (!exportado(m, ll->nombre)) {
        fallo(ll, "not_exported", "the module \"%s\" does not export \"%s\"", s->nombre, ll->nombre);
        return;
    }
    KValue v = vm_global_get(vm, ll->nombre);
    if (ll->tipo == KLL_LEER) {
        if (es_funcion(v) || (kv_is_null(v) && !kv_is_null(buscar_funcion(vm, ll->nombre))))
            fallo(ll, "not_variable", "%s.%s is a function: call it", s->nombre, ll->nombre);
        else
            poner_valor(ll, v, s->nombre, ll->nombre);
        return;
    }
    v = buscar_funcion(vm, ll->nombre);
    if (kv_type(v) != TYPE_USER_FUNCTION) {
        fallo(ll, "not_function", "%s.%s is not a function", s->nombre, ll->nombre);
        return;
    }
    KValue lista = KV_NULL;
    if (ll->args_json && *ll->args_json) {
        char perr[96];
        if (!json_parse(ll->args_json, strlen(ll->args_json), &lista, perr, sizeof perr) || !dc_is_array(lista)) {
            dc_release(lista);
            fallo(ll, "value", "%s.%s: the arguments must be a JSON array", s->nombre, ll->nombre);
            return;
        }
    }
    uint32_t argc = dc_is_array(lista) ? dc_array_len(lista) : 0;
    KValue args[argc ? argc : 1];
    for (uint32_t i = 0; i < argc; i++) {
        args[i] = dc_array_get(lista, i);
        dc_retain(args[i]);
    }
    dc_release(lista);

    pthread_mutex_lock(&D.lock);
    s->hubo_error = false;
    s->ultimo_error[0] = '\0';
    pthread_mutex_unlock(&D.lock);

    bool agotado;
    m->quien = ll->quien;
    KValue r = llamar_con_limite(vm, v, args, argc, &m->cortar, &agotado);
    m->quien = NULL;

    char error[256] = "";
    pthread_mutex_lock(&D.lock);
    if (s->hubo_error) snprintf(error, sizeof error, "%s", s->ultimo_error);
    pthread_mutex_unlock(&D.lock);

    if (agotado && atomic_load(&m->cortar))
        fallo(ll, "not_running", "the module \"%s\" stopped during the call", s->nombre);
    else if (agotado)
        fallo(ll, "timeout", "%s.%s took longer than %d s and was stopped", s->nombre, ll->nombre,
              KMODULO_LIMITE_MS / 1000);
    else if (error[0])
        fallo(ll, "error", "%s.%s: %s", s->nombre, ll->nombre, error);
    else
        poner_valor(ll, r, s->nombre, ll->nombre);
    dc_release(r);
    if (atomic_load(&vm->pending_waiters) > 0)
        LOG_WARN("%s.%s started a waiter: modules do not run waiters while serving", s->nombre, ll->nombre);
    guardar_si_cambio(s, vm);
}

typedef struct {
    KScript* s;
    VM* vm;
} HiloArg;

static void* hilo_modulo(void* arg) {
    HiloArg a = *(HiloArg*)arg;
    free(arg);
    KModulo* m = &a.s->modulo;
    vm_set_current(a.vm);
    for (;;) {
        pthread_mutex_lock(&m->mx);
        while (!m->cola && !m->parar) pthread_cond_wait(&m->cv, &m->mx);
        if (m->parar) {
            pthread_mutex_unlock(&m->mx);
            break;
        }
        KLlamada* ll = m->cola;
        m->cola = ll->sig;
        if (!m->cola) m->cola_fin = NULL;
        m->en_cola--;
        pthread_mutex_unlock(&m->mx);
        ll->sig = NULL;
        atender(a.s, a.vm, ll);
        if (!ll->sin_contar) atomic_fetch_add(&m->llamadas, 1);
        entregar(ll);
        atomic_fetch_add(&m->entregadas, 1);
        kdemonio_avisar();   // por si se pidió pararse (encargos.c)
    }
    vm_set_current(NULL);
    return NULL;
}

void kmodulo_servir(KScript* s) {
    KModulo* m = &s->modulo;
    VM* vm = s->vm;
    vm_scheduler_detach(vm);   // ya terminó; desde ahora solo la toca su hilo
    m->sin_guardar = !aplicar_datos(s->nombre, vm);
    free(m->datos_json);
    m->datos_json = datos_json(m, vm);
    atomic_store(&m->cortar, false);
    pthread_mutex_lock(&m->mx);
    m->parar = false;
    m->sirviendo = true;
    pthread_mutex_unlock(&m->mx);
    HiloArg* arg = malloc(sizeof *arg);
    if (arg) *arg = (HiloArg){ s, vm };
    if (!arg || pthread_create(&m->hilo, NULL, hilo_modulo, arg) != 0) {
        free(arg);
        pthread_mutex_lock(&m->mx);
        m->sirviendo = false;
        pthread_mutex_unlock(&m->mx);
        LOG_ERROR("%s: could not start the module thread", s->nombre);
        return;
    }
    m->hilo_vivo = true;
    pthread_mutex_lock(&D.lock);
    s->estado = KS_SIRVIENDO;
    pthread_mutex_unlock(&D.lock);
    LOG_INFO("%s: serving (%zu exported names)", s->nombre, m->declara.n_exports);
}

void kmodulo_parar(KScript* s) {
    KModulo* m = &s->modulo;
    if (!m->hilo_vivo) return;
    atomic_store(&m->cortar, true);
    pthread_mutex_lock(&m->mx);
    m->parar = true;
    m->sirviendo = false;
    vista_vaciar(m);
    pthread_cond_signal(&m->cv);
    pthread_mutex_unlock(&m->mx);
    // La llamada en curso se corta entre tandas; si está en una espera
    // (await), se cancela: este hilo atiende el socket y no puede quedarse aquí.
    atomic_store(&s->vm->stop_requested, true);
    for (;;) {
        struct timespec hasta;
        clock_gettime(CLOCK_REALTIME, &hasta);
        hasta.tv_nsec += 100000000L;
        if (hasta.tv_nsec >= 1000000000L) { hasta.tv_sec++; hasta.tv_nsec -= 1000000000L; }
        if (pthread_timedjoin_np(m->hilo, NULL, &hasta) != ETIMEDOUT) break;
        waiter_cancel_owner(s->vm, 0);
    }
    atomic_store(&s->vm->stop_requested, false);
    atomic_store(&m->cortar, false);   // si vuelve a cargarse, su código ya puede llamar a otros
    m->hilo_vivo = false;
    // Lo que quedó en la cola no se atiende.
    pthread_mutex_lock(&m->mx);
    KLlamada* ll = m->cola;
    m->cola = m->cola_fin = NULL;
    m->en_cola = 0;
    pthread_mutex_unlock(&m->mx);
    while (ll) {
        KLlamada* sig = ll->sig;
        fallo(ll, "not_running", "the module \"%s\" stopped", s->nombre);
        entregar(ll);
        ll = sig;
    }
    LOG_INFO("%s: no longer serving", s->nombre);
}
