// Las líneas de un .kbc en un archivo aparte, NOMBRE.kbc.map (JSON), para
// que kintsugiVm, el demonio y la VM web digan "app.pz:12:" en los errores
// sin cambiar el formato del bytecode. Lo escribe el compilador junto al
// .kbc; lleva el tamaño y un hash del código, y si no coinciden (un .map de
// otra compilación) no se usa.
//
//   {"version":1,"code_size":N,"code_hash":H,"files":["/ruta/app.pz"],
//    "lines":[pc,línea,archivo, ...],"functions":[[inicio,fin,"nombre"|null], ...],
//    "names":[pc,"texto", ...]}
// names (opcional): el objeto de cada o.metodo(), para "texto is null".
#include "bytecode.h"
#include "utils/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAPA_VERSION 1
#define MAPA_MAX (64u * 1024 * 1024)

uint32_t bcDebugCodeHash(const uint8_t* code, size_t len) {
    uint32_t h = 2166136261u;   // FNV-1a
    for (size_t i = 0; i < len; i++) {
        h ^= code[i];
        h *= 16777619u;
    }
    return h;
}

bool bcDebugSave(const BcDebug* d, const uint8_t* code, size_t len, const char* kbc_path) {
    if (!kbc_path) return false;
    char ruta[4096];
    if ((size_t)snprintf(ruta, sizeof ruta, "%s.map", kbc_path) >= sizeof ruta) return false;
    if (!d || d->nlines == 0) {
        remove(ruta);   // que no quede uno viejo
        return true;
    }
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"version\":%d,\"code_size\":%zu,\"code_hash\":%u,\"files\":[", MAPA_VERSION, len,
                    bcDebugCodeHash(code, len));
    for (uint16_t i = 0; i < d->nfiles; i++) {
        if (i) json_buf_puts(&b, ",");
        json_put_string(&b, d->files[i] ? d->files[i] : "");
    }
    json_buf_puts(&b, "],\"lines\":[");
    for (size_t i = 0; i < d->nlines; i++)
        json_buf_printf(&b, "%s%zu,%u,%u", i ? "," : "", d->lines[i].pc, d->lines[i].line, d->lines[i].file);
    json_buf_puts(&b, "],\"functions\":[");
    for (uint32_t i = 0; i < d->nfunctions; i++) {
        json_buf_printf(&b, "%s[%zu,%zu,", i ? "," : "", d->functions[i].start, d->functions[i].end);
        if (d->functions[i].name) json_put_string(&b, d->functions[i].name);
        else json_buf_puts(&b, "null");
        json_buf_puts(&b, "]");
    }
    json_buf_puts(&b, "],\"names\":[");
    for (size_t i = 0; i < d->nnames; i++) {
        json_buf_printf(&b, "%s%zu,", i ? "," : "", d->names[i].pc);
        json_put_string(&b, d->names[i].text ? d->names[i].text : "");
    }
    json_buf_puts(&b, "]}\n");
    FILE* f = fopen(ruta, "w");
    bool ok = f && b.data && fwrite(b.data, 1, b.len, f) == b.len;
    if (f && fclose(f) != 0) ok = false;
    json_buf_free(&b);
    return ok;
}

static bool numero(KValue v, double max, double* out) {
    if (!kv_is_number(v)) return false;
    double x = kv_to_number(v);
    if (!(x >= 0 && x <= max) || x != (double)(uint64_t)x) return false;
    *out = x;
    return true;
}

BcDebug* bcDebugLoad(const uint8_t* code, size_t len, const char* kbc_path) {
    if (!kbc_path) return NULL;
    char ruta[4096];
    if ((size_t)snprintf(ruta, sizeof ruta, "%s.map", kbc_path) >= sizeof ruta) return NULL;
    FILE* f = fopen(ruta, "rb");
    if (!f) return NULL;
    char* texto = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        if (n + 4096 > cap) {
            cap = cap ? cap * 2 : 8192;
            if (cap > MAPA_MAX) break;
            char* mas = realloc(texto, cap);
            if (!mas) break;
            texto = mas;
        }
        size_t r = fread(texto + n, 1, cap - n, f);
        n += r;
        if (r == 0) break;
    }
    fclose(f);
    BcDebug* d = texto ? bcDebugLoadText(code, len, texto, n) : NULL;
    free(texto);
    return d;
}

BcDebug* bcDebugLoadText(const uint8_t* code, size_t len, const char* texto, size_t n) {
    KValue m = KV_NULL;
    bool ok = texto && json_parse(texto, n, &m, NULL, 0) && dc_is_dict(m);
    int64_t version = 0, size = -1, hash = -1;
    ok = ok && json_get_int(m, "version", &version) && version == MAPA_VERSION &&
         json_get_int(m, "code_size", &size) && (size_t)size == len &&
         json_get_int(m, "code_hash", &hash) && (uint32_t)hash == bcDebugCodeHash(code, len);
    KValue files = ok ? dc_dict_get(m, "files") : KV_NULL;
    KValue lines = ok ? dc_dict_get(m, "lines") : KV_NULL;
    KValue fns = ok ? dc_dict_get(m, "functions") : KV_NULL;
    ok = ok && dc_is_array(files) && dc_array_len(files) <= 65535 && dc_is_array(lines) &&
         dc_array_len(lines) % 3 == 0 && dc_is_array(fns);
    BcDebug* d = ok ? calloc(1, sizeof *d) : NULL;
    if (d) {
        uint32_t nf = dc_array_len(files), nl = dc_array_len(lines) / 3, nfn = dc_array_len(fns);
        d->files = calloc(nf ? nf : 1, sizeof *d->files);
        d->lines = calloc(nl ? nl : 1, sizeof *d->lines);
        d->functions = calloc(nfn ? nfn : 1, sizeof *d->functions);
        ok = d->files && d->lines && d->functions;
        for (uint32_t i = 0; ok && i < nf; i++) {
            KValue s = dc_array_get(files, i);
            ok = dc_is_string(s) && (d->files[i] = strdup(dc_string_chars(s)));
            if (ok) d->nfiles = (uint16_t)(i + 1);
        }
        double pc_prev = -1;
        for (uint32_t i = 0; ok && i < nl; i++) {
            double pc, linea, archivo;
            ok = numero(dc_array_get(lines, 3 * i), (double)len, &pc) && pc >= pc_prev &&
                 numero(dc_array_get(lines, 3 * i + 1), 4294967295.0, &linea) &&
                 numero(dc_array_get(lines, 3 * i + 2), (double)(nf ? nf - 1 : 0), &archivo);
            if (ok) {
                d->lines[i] = (BcDebugLine){ (size_t)pc, (uint32_t)linea, (uint16_t)archivo };
                d->nlines = i + 1;
                pc_prev = pc;
            }
        }
        for (uint32_t i = 0; ok && i < nfn; i++) {
            KValue e = dc_array_get(fns, i);
            double ini, fin;
            ok = dc_is_array(e) && dc_array_len(e) == 3 && numero(dc_array_get(e, 0), (double)len, &ini) &&
                 numero(dc_array_get(e, 1), (double)len, &fin) && ini <= fin;
            if (ok) {
                KValue nombre = dc_array_get(e, 2);
                d->functions[i].start = (size_t)ini;
                d->functions[i].end = (size_t)fin;
                d->functions[i].name = dc_is_string(nombre) ? strdup(dc_string_chars(nombre)) : NULL;
                d->nfunctions = i + 1;
            }
        }
        // names: opcional (los .map de antes no lo llevan); si está mal, se ignora.
        KValue names = ok ? dc_dict_get(m, "names") : KV_NULL;
        uint32_t nn = dc_is_array(names) && dc_array_len(names) % 2 == 0 ? dc_array_len(names) / 2 : 0;
        d->names = nn ? calloc(nn, sizeof *d->names) : NULL;
        double name_prev = -1;
        for (uint32_t i = 0; d->names && i < nn; i++) {
            double pc;
            KValue text = dc_array_get(names, 2 * i + 1);
            if (!numero(dc_array_get(names, 2 * i), (double)len, &pc) || pc < name_prev || !dc_is_string(text)) break;
            char* copy = strdup(dc_string_chars(text));
            if (!copy) break;
            d->names[d->nnames++] = (BcDebugName){ (size_t)pc, copy };
            name_prev = pc;
        }
        if (!ok) {
            bcDebugFree(d);
            d = NULL;
        }
    }
    dc_release(m);
    return d;
}
