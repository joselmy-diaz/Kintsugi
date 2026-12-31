// Memoria de las VMs del demonio (docs/implementation/memoria-y-depurador.md).
//
// Con permiso de administrador se puede ver `root` (lo que comparten todas
// las VMs del proceso) y leer o cambiar las variables globales de cualquier
// script. Nada se lee mientras otro hilo ejecuta esa VM:
//   - un script que corre en el scheduler se toma entre dos cuantos
//     (vm_scheduler_with), como si este hilo fuera un worker;
//   - un módulo que sirve tiene su propio hilo: la petición va a su cola.
#define _GNU_SOURCE
#include "interno.h"
#include "demonio/cliente.h"
#include "VMInstruction.h"
#include "kintsugi_vm_api.h"
#include "logging.h"
#include <string.h>

// ============================================================================
// Valores
// ============================================================================

const char* kmemoria_tipo(KValue v) {
    return kvm_value_type(v);
}

// {"tipo":..., "value":...}: las funciones (y lo que no es JSON) sin valor.
static void entrada(JsonBuf* b, KValue v) {
    const char* tipo = kmemoria_tipo(v);
    json_buf_printf(b, "{\"type\":\"%s\",\"value\":", tipo);
    if (strcmp(tipo, "function") == 0 || strcmp(tipo, "other") == 0) json_buf_puts(b, "null");
    else json_write(b, v);
    json_buf_puts(b, "}");
}

typedef struct {
    JsonBuf* b;
    bool primero;
} Lista;

static bool variable_json(const char* nombre, KValue v, void* ud) {
    Lista* l = ud;
    // Nombres internos del compilador ($props0...): no son del programa.
    if (nombre[0] == '$') return true;
    if (!l->primero) json_buf_puts(l->b, ",");
    l->primero = false;
    json_put_string(l->b, nombre);
    json_buf_puts(l->b, ":");
    entrada(l->b, v);
    return true;
}

static KValue globales(VM* vm) {
    return kv_is_null(vm->globals) ? vm->context : vm->globals;
}

static void poner_resultado(KLlamada* ll, JsonBuf* b) {
    if (b->len > KMEMORIA_VALOR_MAX) {
        json_buf_free(b);
        ll->ok = false;
        snprintf(ll->codigo, sizeof ll->codigo, "limit");
        snprintf(ll->error, sizeof ll->error, "the value is too large (at most %u bytes)", KMEMORIA_VALOR_MAX);
        return;
    }
    ll->ok = true;
    ll->valor_json = json_buf_take(b);
}

static void fallar(KLlamada* ll, const char* codigo, const char* error) {
    ll->ok = false;
    snprintf(ll->codigo, sizeof ll->codigo, "%s", codigo);
    snprintf(ll->error, sizeof ll->error, "%s", error);
}

void kmemoria_atender(VM* vm, KLlamada* ll) {
    KValue g = globales(vm);
    if (!dc_is_dict(g)) {
        fallar(ll, "not_running", "the script has no variables");
        return;
    }
    JsonBuf b;
    json_buf_init(&b);
    if (ll->tipo == KLL_MEM_LEER && !ll->nombre[0]) {
        Lista l = { &b, true };
        json_buf_puts(&b, "{");
        dc_dict_foreach(g, variable_json, &l);
        json_buf_puts(&b, "}");
        poner_resultado(ll, &b);
        return;
    }
    if (!dc_dict_has(g, ll->nombre)) {
        json_buf_free(&b);
        char error[200];
        snprintf(error, sizeof error, "there is no global variable \"%s\"", ll->nombre);
        fallar(ll, "not_variable", error);
        return;
    }
    if (ll->tipo == KLL_MEM_PONER) {
        KValue nuevo = KV_NULL;
        char perr[96] = "";
        const char* texto = ll->args_json ? ll->args_json : "";
        if (!json_parse(texto, strlen(texto), &nuevo, perr, sizeof perr)) {
            json_buf_free(&b);
            char error[200];
            snprintf(error, sizeof error, "the value is not valid JSON: %s", perr);
            fallar(ll, "value", error);
            return;
        }
        // Lo que había: el que lo cambia ve qué pisó.
        entrada(&b, dc_dict_get(g, ll->nombre));
        vm_global_set(vm, ll->nombre, nuevo);
        dc_release(nuevo);
        LOG_INFO("memory: %s changed", ll->nombre);
        poner_resultado(ll, &b);
        return;
    }
    entrada(&b, dc_dict_get(g, ll->nombre));
    poner_resultado(ll, &b);
}

// ============================================================================
// Resumen: root y scripts
// ============================================================================

typedef struct {
    JsonBuf* b;
    bool primero;
} Raiz;

static bool raiz_entrada(const char* nombre, KValue v, void* ud) {
    Raiz* r = ud;
    if (!r->primero) json_buf_puts(r->b, ",");
    r->primero = false;
    json_buf_puts(r->b, "{\"name\":");
    json_put_string(r->b, nombre);
    // Solo el tipo: el contenido de un contexto lo cambia su VM en otro hilo.
    json_buf_printf(r->b, ",\"type\":\"%s\"}", kmemoria_tipo(v));
    return true;
}

void kmemoria_resumen_json(JsonBuf* b) {
    json_buf_printf(b, "{\"version\":%d,\"ok\":true,\"root\":[", KPROTOCOLO_VERSION);
    Raiz r = { b, true };
    pthread_rwlock_rdlock(&root_lock);
    if (dc_is_dict(root)) dc_dict_foreach(root, raiz_entrada, &r);
    pthread_rwlock_unlock(&root_lock);
    json_buf_puts(b, "],\"scripts\":[");
    pthread_mutex_lock(&D.lock);
    for (size_t i = 0; i < D.n_scripts; i++) {
        KScript* s = D.scripts[i];
        if (i) json_buf_puts(b, ",");
        json_buf_puts(b, "{\"name\":");
        json_put_string(b, s->nombre);
        json_buf_printf(b, ",\"state\":\"%s\",\"running\":%s}", kscript_estado_texto(s->estado),
                        s->vm ? "true" : "false");
    }
    pthread_mutex_unlock(&D.lock);
    json_buf_puts(b, "]}");
}
