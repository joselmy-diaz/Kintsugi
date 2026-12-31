// Cómo dicen llamarse los equipos que se emparejaron pidiéndolo (peticiones.c): su token se hizo antes de
// saber quién lo usaría, y se llama MODULO-N. Es solo para enseñarlo: lo que puede cada uno va con el
// nombre de su token, y dos equipos pueden decir que se llaman igual.
//
// state/pair_names.json: {TOKEN: EQUIPO}. Todo, del hilo principal.
#include "protocolo.h"
#include "logging.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ARCHIVO_MAX (64u * 1024)

static KValue g_nombres = KV_NULL;   // null: sin leer

static void ruta(char* out, size_t size) { snprintf(out, size, "%s/pair_names.json", D.op.rutas.estado); }

static void leer(void) {
    if (!kv_is_null(g_nombres)) return;
    char donde[PATH_MAX + 32], err[96];
    ruta(donde, sizeof donde);
    size_t len = 0;
    char* texto = kleer_archivo(donde, ARCHIVO_MAX, &len, NULL, 0);
    if (texto && (!json_parse(texto, len, &g_nombres, err, sizeof err) || !dc_is_dict(g_nombres))) {
        dc_release(g_nombres);
        g_nombres = KV_NULL;
    }
    free(texto);
    if (kv_is_null(g_nombres)) g_nombres = dc_tree_new();
}

const char* knombres_de(const char* token) {
    leer();
    const char* equipo = json_get_string(g_nombres, token);
    return equipo ? equipo : "";
}

static bool copiar(const char* token, KValue valor, void* ud) {
    char archivo[PATH_MAX + KNOMBRE_MAX + 8];
    snprintf(archivo, sizeof archivo, "%s/%s.json", D.op.rutas.remoto, token);
    if (dc_is_string(valor) && knombre_valido(token) && access(archivo, F_OK) == 0) dc_dict_put(*(KValue*)ud, token, valor);
    return true;
}

void knombres_poner(const char* token, const char* equipo) {
    if (strcmp(knombres_de(token), equipo) == 0) return;
    KValue nuevo = equipo[0] ? dc_string_new(equipo) : KV_NULL, quedan = dc_tree_new();
    dc_dict_put(g_nombres, token, nuevo);
    dc_release(nuevo);
    dc_dict_foreach(g_nombres, copiar, &quedan);   // sin los de tokens que ya no están
    dc_release(g_nombres);
    g_nombres = quedan;
    JsonBuf b;
    json_buf_init(&b);
    json_write(&b, g_nombres);
    char donde[PATH_MAX + 32], err[256] = "";
    ruta(donde, sizeof donde);
    if (!b.data || !kescribir_atomico(donde, b.data, b.len, 0600, err, sizeof err)) LOG_ERROR("Could not save the names of the computers: %s", err);
    json_buf_free(&b);
}

void knombres_soltar(void) {
    dc_release(g_nombres);
    g_nombres = KV_NULL;
}

// pair-names: {"names":{TOKEN: EQUIPO}}
void korden_pair_names(KConexionD* c, const KPeticion* p) {
    (void)p;
    leer();
    JsonBuf b;
    krespuesta_abrir(&b);
    json_buf_puts(&b, ",\"names\":");
    json_write(&b, g_nombres);
    krespuesta_enviar(c, &b);
}
