// El bytecode final: tabla de funciones, código principal y cuerpos, con su depuración.
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Información de depuración (solo en memoria, no va al .kbc): las marcas
// de línea de cada bloque pasan a su posición final y se ordenan; cada
// función guarda dónde está su cuerpo, su nombre y el de sus locales.
static int piece_line_cmp(const void* a, const void* b) {
    const BcDebugLine* x = a;
    const BcDebugLine* y = b;
    return x->pc < y->pc ? -1 : x->pc > y->pc;
}

static int piece_name_cmp(const void* a, const void* b) {
    const BcDebugName* x = a;
    const BcDebugName* y = b;
    return x->pc < y->pc ? -1 : x->pc > y->pc;
}

static char* piece_strdup_kv(KValue s) {
    return dc_is_string(s) ? strdup(dc_string_chars(s)) : NULL;
}

static void piece_build_debug(Compiler* c, const size_t* start, uint32_t count) {
    BcStruct* bc = c->bc;
    bcDebugFree(bc->debug);
    bc->debug = NULL;
    if (bc->dbg_count == 0) return;
    BcDebug* d = calloc(1, sizeof *d);
    if (!d) return;
    d->lines = malloc(bc->dbg_count * sizeof *d->lines);
    uint16_t nfiles = 0;
    for (size_t i = 0; d->lines && i < bc->dbg_count; i++) {
        const BcLineMark* m = &bc->dbg_marks[i];
        if (m->block > count) continue;
        d->lines[d->nlines++] = (BcDebugLine){ start[m->block] + m->at, m->line, m->file };
        if (m->file >= nfiles) nfiles = (uint16_t)(m->file + 1);
    }
    if (d->nlines > 1) qsort(d->lines, d->nlines, sizeof *d->lines, piece_line_cmp);
    // Varias marcas en el mismo pc (bloques vacíos): vale la última.
    size_t out = 0;
    for (size_t i = 0; i < d->nlines; i++) {
        if (out > 0 && d->lines[out - 1].pc == d->lines[i].pc) d->lines[out - 1] = d->lines[i];
        else if (out > 0 && d->lines[out - 1].line == d->lines[i].line && d->lines[out - 1].file == d->lines[i].file) continue;
        else d->lines[out++] = d->lines[i];
    }
    d->nlines = out;
    d->files = calloc(nfiles ? nfiles : 1, sizeof *d->files);
    if (d->files) {
        d->nfiles = nfiles;
        for (uint16_t i = 0; i < nfiles; i++) {
            const char* f = token_file_name(i);
            d->files[i] = strdup(f ? f : "");
        }
    }
    d->functions = count ? calloc(count, sizeof *d->functions) : NULL;
    if (d->functions) {
        d->nfunctions = count;
        for (uint32_t k = 0; k < count; k++) {
            BcDebugFunction* f = &d->functions[k];
            f->start = start[k + 1];
            f->end = f->start + (kv_is_null(c->fns[k].body) ? 0 : dc_buffer_ptr(c->fns[k].body)->head);
            f->name = piece_strdup_kv(c->fns[k].dname);
            KValue locals = c->fns[k].locals;
            uint32_t n = dc_is_array(locals) ? dc_array_len(locals) : 0;
            f->locals = n ? calloc(n, sizeof *f->locals) : NULL;
            if (f->locals) {
                f->nlocals = n;
                for (uint32_t i = 0; i < n; i++) f->locals[i] = piece_strdup_kv(dc_array_get(locals, i));
            }
        }
    }
    // Los nombres de o.metodo(), en su posición final y por orden.
    d->names = bc->dbg_ncount ? calloc(bc->dbg_ncount, sizeof *d->names) : NULL;
    for (size_t i = 0; d->names && i < bc->dbg_ncount; i++) {
        const BcNameMark* m = &bc->dbg_names[i];
        if (m->block > count) continue;
        char* text = strdup(m->text);
        if (text) d->names[d->nnames++] = (BcDebugName){ start[m->block] + m->at, text };
    }
    if (d->nnames > 1) qsort(d->names, d->nnames, sizeof *d->names, piece_name_cmp);
    bc->debug = d;
}

// Arma el bytecode final: [FUNCTIONS tabla][código principal][JMP fin]
// [cuerpo 0][cuerpo 1]...
// Sin funciones queda igual. La tabla es lo primero del código. La cabecera lleva "functions" (cuántas)
// y "exports" (los nombres de !# export).

bool piece_link(Compiler* c) {
    BcStruct* bc = c->bc;
    uint32_t count = c->fn_next;
    if (dc_is_array(c->exports) && dc_array_len(c->exports) > 0)
        dc_dict_put(bc->header, "exports", c->exports);
    if (count == 0) {
        size_t zero = 0;
        piece_build_debug(c, &zero, 0);
        return true;
    }
    if (count > 65535) {
        token_report(KV_NULL, TOKEN_REPORT_ERROR, "too many functions (at most 65535)");
        return false;
    }
    DcBuffer* main_code = bc->buffer;
    size_t bodies = 0;   // lo que salta el JMP
    for (uint32_t k = 0; k < count; k++) {
        if (kv_is_null(c->fns[k].body)) return false;
        bodies += dc_buffer_ptr(c->fns[k].body)->head;
    }
    KValue out_obj = dc_buffer_new(main_code->head + bodies + 16 * count + 64);
    DcBuffer* out = dc_buffer_ptr(out_obj);
    uint8_t op = OP_FUNCTIONS;
    uint16_t n16 = (uint16_t)count;
    dcb_write(out, &op, 1);
    dcb_write(out, &n16, sizeof n16);
    size_t* rel_at = malloc(count * sizeof *rel_at);
    if (!rel_at) { dc_release(out_obj); return false; }
    for (uint32_t k = 0; k < count; k++) {
        bc_jump_t zero = 0;
        uint8_t flags = kv_is_null(c->fns[k].name) ? 0 : 1;
        rel_at[k] = out->head;
        dcb_write(out, &zero, BC_JUMP_SIZE);
        dcb_write(out, &c->fns[k].params, 1);
        dcb_write(out, &flags, 1);
        if (flags & 1) dc_serialize(out, c->fns[k].name);   // sin referencias: otro bloque
    }
    size_t table_end = out->head;
    dcb_write(out, main_code->buffer, main_code->head);
    op = OP_JMP;
    bc_jump_t over = (bc_jump_t)bodies;
    if (bodies > INT32_MAX) { free(rel_at); dc_release(out_obj); return false; }
    dcb_write(out, &op, 1);
    dcb_write(out, &over, BC_JUMP_SIZE);
    for (uint32_t k = 0; k < count; k++) {
        bc_jump_t rel = (bc_jump_t)(out->head - table_end);
        memcpy(out->buffer + rel_at[k], &rel, BC_JUMP_SIZE);
        DcBuffer* body = dc_buffer_ptr(c->fns[k].body);
        dcb_write(out, body->buffer, body->head);
    }
    free(rel_at);
    // Referencias entre bloques: ahora se sabe dónde empieza cada uno.
    size_t* start = malloc((count + 1) * sizeof *start);
    bool xok = start != NULL;
    if (xok) {
        start[0] = table_end;
        size_t at = table_end + main_code->head + 1 + BC_JUMP_SIZE;
        for (uint32_t k = 0; k < count; k++) {
            start[k + 1] = at;
            at += dc_buffer_ptr(c->fns[k].body)->head;
        }
    }
    for (size_t i = 0; xok && i < bc->xref_count; i++) {
        BcCrossRef* x = &bc->xrefs[i];
        if (x->block > count || x->target_block >= x->block) { xok = false; break; }
        size_t field = start[x->block] + x->at;
        uint64_t d = (uint64_t)(field - 1) - (uint64_t)(start[x->target_block] + x->target_at);
        if (d == 0 || d >= (1u << 28)) { xok = false; break; }
        uint8_t enc[BC_XREF_WIDTH] = {
            (uint8_t)((d & 0x7F) | 0x80), (uint8_t)(((d >> 7) & 0x7F) | 0x80),
            (uint8_t)(((d >> 14) & 0x7F) | 0x80), (uint8_t)((d >> 21) & 0x7F) };
        memcpy(out->buffer + field, enc, sizeof enc);
    }
    if (xok) piece_build_debug(c, start, count);
    free(start);
    if (!xok) {
        fprintf(stderr, "❌ Error: could not link the operands between functions\n");
        dc_release(out_obj);
        return false;
    }
    free(bc->xrefs);
    bc->xrefs = NULL;
    bc->xref_count = bc->xref_cap = 0;
    if (bc->has_shared) dc_release(bc->shared_constants);
    bc->has_shared = false;
    dc_dict_put(bc->header, "functions", kv_int(count));   // la tabla es OP_FUNCTIONS
    dc_release(bc->buffer_obj);
    bc->buffer_obj = out_obj;
    bc->buffer = out;
    if (bc->has_constants) dc_release(bc->constants);   // las posiciones ya no valen
    bc->has_constants = false;
    bc->constants = KV_NULL;
    return true;
}
