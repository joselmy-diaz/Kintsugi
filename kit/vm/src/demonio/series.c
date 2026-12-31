// La serie más alta que se vio de cada script (state/serials.json), para que un
// token antiguo no vuelva a valer. Solo el hilo principal.
#define _GNU_SOURCE
#include "interno.h"
#include "logging.h"
#include <stdlib.h>
#include <string.h>

static struct {
    char   (*nombres)[KNOMBRE_MAX + 1];
    int64_t* series;
    size_t   n;
} g_series;

int64_t kseries_vista(const char* nombre) {
    for (size_t i = 0; i < g_series.n; i++)
        if (strcmp(g_series.nombres[i], nombre) == 0) return g_series.series[i];
    return -1;
}

static void kseries_guardar(void);

static void agregar(const char* nombre, int64_t serie) {
    void* n = realloc(g_series.nombres, (g_series.n + 1) * sizeof *g_series.nombres);
    if (!n) return;
    g_series.nombres = n;
    void* s = realloc(g_series.series, (g_series.n + 1) * sizeof *g_series.series);
    if (!s) return;
    g_series.series = s;
    snprintf(g_series.nombres[g_series.n], KNOMBRE_MAX + 1, "%s", nombre);
    g_series.series[g_series.n++] = serie;
}

void kseries_anotar(const char* nombre, int64_t serie) {
    size_t i = 0;
    while (i < g_series.n && strcmp(g_series.nombres[i], nombre) != 0) i++;
    if (i == g_series.n) agregar(nombre, serie);
    else if (serie > g_series.series[i]) g_series.series[i] = serie;
    else return;
    kseries_guardar();
}

static bool series_entrada(const char* clave, KValue valor, void* ud) {
    (void)ud;
    if (knombre_valido(clave) && kv_is_number(valor)) agregar(clave, kv_to_int64(valor));
    return true;
}

void kseries_cargar(void) {
    char ruta[PATH_MAX + 16];
    snprintf(ruta, sizeof ruta, "%s/serials.json", D.op.rutas.estado);
    size_t len;
    char* texto = kleer_archivo(ruta, 1024 * 1024, &len, NULL, 0);
    if (!texto) return;
    KValue obj;
    if (json_parse(texto, len, &obj, NULL, 0) && dc_is_dict(obj)) dc_dict_foreach(obj, series_entrada, NULL);
    dc_release(obj);
    free(texto);
}

static void kseries_guardar(void) {
    JsonBuf b;
    json_buf_init(&b);
    json_buf_puts(&b, "{");
    for (size_t i = 0; i < g_series.n; i++) {
        if (i) json_buf_puts(&b, ",");
        json_put_string(&b, g_series.nombres[i]);
        json_buf_printf(&b, ":%lld", (long long)g_series.series[i]);
    }
    json_buf_puts(&b, "}\n");
    char ruta[PATH_MAX + 16];
    snprintf(ruta, sizeof ruta, "%s/serials.json", D.op.rutas.estado);
    char err[256];
    if (!kescribir_atomico(ruta, b.data, b.len, 0600, err, sizeof err))
        LOG_ERROR("Could not save the token serials: %s", err);
    json_buf_free(&b);
}

void kseries_liberar(void) {
    free(g_series.nombres);
    free(g_series.series);
    memset(&g_series, 0, sizeof g_series);
}
