#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>
#include "logging.h"
#include "DataCore.h"
#include "VMInstruction.h"
#include "bytecode.h"
#include "jit/jit.h"
// ============================================================================
// Información de depuración (solo en memoria)
// ============================================================================

void bcSetPosition(BcStruct* bc, uint32_t line, uint16_t file) {
    if (!bc || line == 0) return;   // 0: un token que no sale del texto
    bc->dbg_line = line;
    bc->dbg_file = file;
}

void bcNoteName(BcStruct* bc, const char* text) {
    if (!bc || !text || !*text || !bc->buffer) return;
    if (bc->dbg_ncount == bc->dbg_ncap) {
        size_t cap = bc->dbg_ncap ? bc->dbg_ncap * 2 : 32;
        BcNameMark* grown = realloc(bc->dbg_names, cap * sizeof *grown);
        if (!grown) return;
        bc->dbg_names = grown;
        bc->dbg_ncap = cap;
    }
    char* copy = strdup(text);
    if (!copy) return;
    bc->dbg_names[bc->dbg_ncount++] = (BcNameMark){ bc->block, (uint32_t)bc->buffer->head, copy };
}

const char* bcDebugNameAt(const BcDebug* d, size_t pc) {
    if (!d || !d->names) return NULL;
    size_t lo = 0, hi = d->nnames;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (d->names[mid].pc < pc) lo = mid + 1;
        else hi = mid;
    }
    return lo < d->nnames && d->names[lo].pc == pc ? d->names[lo].text : NULL;
}

// Antes de escribir cada opcode: una marca si cambió la línea en este bloque.
static void bcMark(BcStruct* bc) {
    if (bc->dbg_line == 0) return;
    for (size_t i = bc->dbg_count; i > 0; i--) {
        BcLineMark* m = &bc->dbg_marks[i - 1];
        if (m->block != bc->block) continue;
        if (m->line == bc->dbg_line && m->file == bc->dbg_file) return;
        break;
    }
    if (bc->dbg_count == bc->dbg_cap) {
        size_t cap = bc->dbg_cap ? bc->dbg_cap * 2 : 64;
        BcLineMark* grown = realloc(bc->dbg_marks, cap * sizeof *grown);
        if (!grown) return;   // sin memoria: solo se pierde la línea
        bc->dbg_marks = grown;
        bc->dbg_cap = cap;
    }
    bc->dbg_marks[bc->dbg_count++] = (BcLineMark){ bc->block, (uint32_t)bc->buffer->head,
                                                    bc->dbg_line, bc->dbg_file };
}

bool bcDebugWhere(const BcDebug* d, size_t pc, uint32_t* line, const char** file) {
    if (!d || d->nlines == 0 || pc < d->lines[0].pc) return false;
    size_t lo = 0, hi = d->nlines;   // la última entrada con lines[i].pc <= pc
    while (hi - lo > 1) {
        size_t mid = lo + (hi - lo) / 2;
        if (d->lines[mid].pc <= pc) lo = mid;
        else hi = mid;
    }
    if (line) *line = d->lines[lo].line;
    if (file) *file = d->lines[lo].file < d->nfiles ? d->files[d->lines[lo].file] : NULL;
    return true;
}

const BcDebugFunction* bcDebugFunctionAt(const BcDebug* d, size_t pc) {
    for (uint32_t i = 0; d && i < d->nfunctions; i++)
        if (pc >= d->functions[i].start && pc < d->functions[i].end) return &d->functions[i];
    return NULL;
}

void bcDebugFree(BcDebug* d) {
    if (!d) return;
    free(d->lines);
    for (uint16_t i = 0; i < d->nfiles; i++) free(d->files[i]);
    free(d->files);
    for (uint32_t i = 0; i < d->nfunctions; i++) {
        free(d->functions[i].name);
        for (uint32_t j = 0; j < d->functions[i].nlocals; j++) free(d->functions[i].locals[j]);
        free(d->functions[i].locals);
    }
    free(d->functions);
    for (size_t i = 0; i < d->nnames; i++) free(d->names[i].text);
    free(d->names);
    free(d);
}

// Paso de un for-in: OP_FOR, nombre de la variable y offset de salida.
// Devuelve la posición del offset para parchearlo con patchJump.
size_t emitFor(BcStruct* bc, const char* varname, bc_jump_t exit_offset) {
    if (!bc || !bc->buffer || !varname) return 0;
    uint8_t op = OP_FOR;
    bcMark(bc);
    dcb_write(bc->buffer, &op, sizeof(uint8_t));
    KValue name_obj = dc_string_new(varname);
    bcEmitOperand(bc, name_obj);
    dc_release(name_obj);
    size_t position = bc->buffer->head;   // offset de salida (se parchea)
    dcb_write(bc->buffer, &exit_offset, BC_JUMP_SIZE);
    return position;
}

// ============================================================================
// OPERANDOS: los repetidos van como referencia al primero
// ============================================================================

static size_t varint_size(uint64_t v) {
    size_t n = 1;
    while (v >= 0x80) { v >>= 7; n++; }
    return n;
}

bool bcEmitOperand(BcStruct* bc, KValue value) {
    if (!bc || !bc->buffer) return false;
    KValue tmp_obj = dc_buffer_new(64);
    DcBuffer* tmp = dc_buffer_ptr(tmp_obj);
    bool ok = tmp && dc_serialize(tmp, value);
    if (!ok) {
        dc_release(tmp_obj);
        return false;
    }
    size_t here = bc->buffer->head;
    // Una referencia ocupa al menos 2 bytes: solo vale para operandos largos.
    if (tmp->head > 2) {
        char* key = malloc(tmp->head * 2 + 1);
        if (key) {
            static const char hex[] = "0123456789abcdef";
            for (size_t i = 0; i < tmp->head; i++) {
                key[2 * i] = hex[(uint8_t)tmp->buffer[i] >> 4];
                key[2 * i + 1] = hex[(uint8_t)tmp->buffer[i] & 15];
            }
            key[tmp->head * 2] = '\0';
            if (!bc->has_constants) {
                bc->constants = dc_tree_new();
                bc->has_constants = true;
            }
            KValue previous = dc_dict_get(bc->constants, key);
            if (!kv_is_null(previous)) {
                uint64_t distance = (uint64_t)(here - (size_t)kv_to_int64(previous));
                if (1 + varint_size(distance) < tmp->head) {
                    uint8_t ref = BC_OPERAND_REF;
                    dcb_write(bc->buffer, &ref, 1);
                    dc_write_varint(bc->buffer, distance);
                    free(key);
                    dc_release(tmp_obj);
                    return true;
                }
            }
            // En un cuerpo de función: ¿está en el principal o en una función anterior?
            KValue shared = bc->has_shared ? dc_dict_get(bc->shared_constants, key) : KV_NULL;
            if (bc->block > 0 && dc_is_array(shared) && 1 + BC_XREF_WIDTH < tmp->head) {
                uint32_t tb = (uint32_t)kv_to_int64(dc_array_get(shared, 0));
                if (tb < bc->block && bc->xref_count < UINT32_MAX) {
                    if (bc->xref_count == bc->xref_cap) {
                        size_t cap = bc->xref_cap ? bc->xref_cap * 2 : 64;
                        BcCrossRef* grown = realloc(bc->xrefs, cap * sizeof *grown);
                        if (grown) { bc->xrefs = grown; bc->xref_cap = cap; }
                    }
                    if (bc->xref_count < bc->xref_cap) {
                        uint8_t ref[1 + BC_XREF_WIDTH] = { BC_OPERAND_REF, 0x80, 0x80, 0x80, 0x00 };
                        bc->xrefs[bc->xref_count++] = (BcCrossRef){
                            bc->block, (uint32_t)(here + 1),
                            tb, (uint32_t)kv_to_int64(dc_array_get(shared, 1)) };
                        dcb_write(bc->buffer, ref, sizeof ref);
                        free(key);
                        dc_release(tmp_obj);
                        return true;
                    }
                }
            }
            // La más reciente: las referencias quedan cortas.
            dc_dict_put(bc->constants, key, kv_int((int64_t)here));
            // Para los otros bloques: la del principal o la de la función más baja.
            if (!bc->has_shared) {
                bc->shared_constants = dc_table_new(64);
                bc->has_shared = true;
            }
            if (!dc_is_array(shared) || (uint32_t)kv_to_int64(dc_array_get(shared, 0)) > bc->block) {
                KValue where = dc_array_new(2);
                dc_array_push(where, kv_int(bc->block));
                dc_array_push(where, kv_int((int64_t)here));
                dc_dict_put(bc->shared_constants, key, where);
                dc_release(where);
            }
            free(key);
        }
    }
    ok = dcb_write(bc->buffer, tmp->buffer, tmp->head);
    dc_release(tmp_obj);
    return ok;
}

// ============================================================================
// IMPORTS
// ============================================================================

static void put(KValue dict, const char* key, KValue value) {
    dc_dict_put(dict, key, value);   // retain del valor
    dc_release(value);
}

static KValue newImport(const char* name, uint8_t type) {
    KValue import = dc_tree_new();
    put(import, "name", dc_string_new(name));
    put(import, "type", kv_int(type));
    return import;
}

bool addImport(KValue header, const char* name, uint8_t type) {
    if (!dc_is_dict(header) || !name) return false;
    KValue imports = dc_dict_get(header, "imports");   // prestado
    if (kv_is_null(imports)) {
        imports = dc_array_new(3);
        dc_dict_put(header, "imports", imports);
        dc_release(imports);                            // lo mantiene el header
    }
    KValue import = newImport(name, type);
    dc_array_push(imports, import);
    dc_release(import);
    return true;
}

// ============================================================================
// HEADER
// ============================================================================

static KValue headerCreate(typeFile type) {
    KValue header = dc_tree_new();
    put(header, "type", kv_int(type));
    return header;
}

// ============================================================================
// BCSTRUCT MANAGEMENT
// ============================================================================

BcStruct* initStructureBc(const char* filename, typeFile type) {
    
    BcStruct* bcStruct = (BcStruct*)calloc(1, sizeof(BcStruct));
    if (!bcStruct) return NULL;
    
        bcStruct->header = headerCreate(type);
    bcStruct->buffer_obj = dc_buffer_new(4096);   // crece si hace falta
    bcStruct->buffer = dc_buffer_ptr(bcStruct->buffer_obj);
    bcStruct->filename = filename;
    
    return bcStruct;
}

void freeBcStruct(BcStruct* bcStruct) {
    if (!bcStruct) return;
    for (size_t i = 0; i < bcStruct->operands_size; i++)
        if (bcStruct->operands[i].end) dc_release(bcStruct->operands[i].value);
    free(bcStruct->operands);
    for (size_t i = 0; i < bcStruct->fast_size; i++)
        if (bcStruct->fast[i].end) dc_release(bcStruct->fast[i].value);
    free(bcStruct->fast);
    for (uint32_t i = 0; i < bcStruct->shapes_count; i++)
        for (uint32_t k = 0; k < bcStruct->shapes[i].shape.count; k++) dc_release(bcStruct->shapes[i].keys[k]);
    free(bcStruct->shapes);
    free(bcStruct->cells);
#if VM_HAS_JIT
    vm_jit_free(bcStruct);
#endif

    dc_release(bcStruct->buffer_obj);
    dc_release(bcStruct->header);
    if (bcStruct->has_constants) dc_release(bcStruct->constants);
    if (bcStruct->has_shared) dc_release(bcStruct->shared_constants);
    free(bcStruct->xrefs);
    free(bcStruct->dbg_marks);
    for (size_t i = 0; i < bcStruct->dbg_ncount; i++) free(bcStruct->dbg_names[i].text);
    free(bcStruct->dbg_names);
    bcDebugFree(bcStruct->debug);
    free(bcStruct);
}

// ============================================================================
// FUNCIONES DE EMISIÓN UNIFICADAS - OPTIMIZADAS
// ============================================================================
// En lugar de 20+ funciones casi idénticas, usamos solo 5 funciones genéricas
// Esto reduce ~300 líneas de código redundante y centraliza validaciones
// ============================================================================

/**
 * @brief Emite un opcode simple de 1 byte sin argumentos
 * @param bc Estructura de bytecode
 * @param opcode Código de operación (OP_ADD, OP_POP, etc.)
 */
void emitOp(BcStruct* bc, uint8_t opcode) {
    if (!bc || !bc->buffer) return;
    bcMark(bc);
    dcb_write(bc->buffer, &opcode, sizeof(uint8_t));
}

/**
 * @brief Emite un opcode seguido de un objeto serializado
 * @param bc Estructura de bytecode
 * @param opcode Código de operación
 * @param data Objeto a serializar (número, string, etc.)
 */
void emitOpValue(BcStruct* bc, uint8_t opcode, KValue data) {
    if (!bc || !bc->buffer) return;
    bcMark(bc);
    dcb_write(bc->buffer, &opcode, sizeof(uint8_t));
    if (!bcEmitOperand(bc, data))
        LOG_ERROR("emitOpValue: could not serialize the operand (type %u)", kv_type(data));
}

/**
 * @brief Emite un opcode de variable con nombre
 * @param bc Estructura de bytecode
 * @param opcode Código de operación (OP_LOAD_VAR, OP_STORE_VAR)
 * @param varname Nombre de la variable
 */
void emitOpVar(BcStruct* bc, uint8_t opcode, const char* varname) {
    if (!bc || !bc->buffer || !varname) return;
    bcMark(bc);
    dcb_write(bc->buffer, &opcode, sizeof(uint8_t));
    KValue keyObj = dc_string_new(varname);
    bcEmitOperand(bc, keyObj);
    dc_release(keyObj);
}


/**
 * @brief Emite un opcode de salto con offset
 * @param bc Estructura de bytecode
 * @param opcode Código de operación (OP_JMP, OP_JZ)
 * @param offset Desplazamiento relativo del salto
 */
void emitOpJump(BcStruct* bc, uint8_t opcode, bc_jump_t offset) {
    if (!bc || !bc->buffer) return;
    bcMark(bc);
    dcb_write(bc->buffer, &opcode, sizeof(uint8_t));
    dcb_write(bc->buffer, &offset, BC_JUMP_SIZE);
}

// OP_CALL argc: la función y luego sus argumentos ya están en el stack.
void emitOpArg(BcStruct* bc, int8_t argc) {
    emitOpByte(bc, OP_CALL, (uint8_t)argc);
}

// ============================================================================
// BACKPATCHING - Para saltos condicionales
// ============================================================================

// Retorna la posición actual en el buffer
size_t getCurrentOffset(BcStruct* bc) {
    if (!bc || !bc->buffer) return 0;
    return bc->buffer->head;
}

// Parchea un offset de salto en una posición específica
bc_jump_t bcJumpOffset(BcStruct* bc, int64_t offset) {
    if (offset < INT32_MIN || offset > INT32_MAX) {
        if (bc && !bc->jump_overflow) {
            fprintf(stderr, "❌ Error: the program is too long (a jump of %lld bytes). "
                            "Split it into several files.\n", (long long)offset);
        }
        if (bc) bc->jump_overflow = true;
        return 0;
    }
    return (bc_jump_t)offset;
}

// Sin parchear, el campo lleva 0 o cuánto hay que retroceder hasta otro campo
// que sale al mismo sitio (emitForwardJump los encadena).
void patchJump(BcStruct* bc, size_t position) {
    if (!bc || !bc->buffer) return;
    bc->landing_block = bc->block;
    bc->landing = bc->buffer->head;
    for (bc_jump_t back = 1; back != 0; position -= (size_t)back) {
        memcpy(&back, bc->buffer->buffer + position, BC_JUMP_SIZE);
        int64_t distance = (int64_t)bc->buffer->head - (int64_t)(position + BC_JUMP_SIZE);
        bc_jump_t offset = bcJumpOffset(bc, distance);
        memcpy(bc->buffer->buffer + position, &offset, BC_JUMP_SIZE);
    }
}

// ============================================================================
// SERIALIZATION
// ============================================================================

bool serializeBc(BcStruct *bcStruct) {
    if (!bcStruct || !bcStruct->buffer || kv_is_null(bcStruct->header)) return false;

    KValue out_obj = dc_buffer_new(2048);
    DcBuffer* out = dc_buffer_ptr(out_obj);
    if (!out) return false;

    // Magic number y versión
    uint32_t magic = KINTSUGI_MAGIC;
    uint32_t version = BYTECODE_VERSION;
    dcb_write(out, &magic, sizeof(uint32_t));
    dcb_write(out, &version, sizeof(uint32_t));

    // Header y bytecode
    dc_serialize(out, bcStruct->header);
    dcb_write(out, bcStruct->buffer->buffer, bcStruct->buffer->head);

    bool result = dc_buffer_write_file(out_obj, bcStruct->filename);
    dc_release(out_obj);

    if (result) {
        LOG_INFO("Bytecode guardado: %s (%zu bytes)", bcStruct->filename, bcStruct->buffer->head);
    }
    return result;
}

bool serializeBcMemory(const BcStruct* bc, uint8_t** data, size_t* len) {
    *data = NULL;
    *len = 0;
    if (!bc || !bc->buffer || kv_is_null(bc->header)) return false;
    KValue out_obj = dc_buffer_new(bc->buffer->head + 1024);
    DcBuffer* out = dc_buffer_ptr(out_obj);
    if (!out) return false;
    uint32_t magic = KINTSUGI_MAGIC;
    uint32_t version = BYTECODE_VERSION;
    dcb_write(out, &magic, sizeof(uint32_t));
    dcb_write(out, &version, sizeof(uint32_t));
    dc_serialize(out, bc->header);
    dcb_write(out, bc->buffer->buffer, bc->buffer->head);
    *data = malloc(out->head);
    if (*data) {
        memcpy(*data, out->buffer, out->head);
        *len = out->head;
    }
    dc_release(out_obj);
    return *data != NULL;
}

// Lee el bytecode que ya está en `tmp_obj` (se queda con él y lo suelta).
static BcStruct* deserialize_buffer(KValue tmp_obj, const char* filename) {
    DcBuffer* tmp = dc_buffer_ptr(tmp_obj);
    BcStruct* bcStruct = NULL;
    if (tmp->head < 8) {
        LOG_ERROR("File too small: %s", filename);
        goto fail;
    }

    uint32_t magic, version;
    dcb_read(tmp, &magic, sizeof(uint32_t));
    if (magic != KINTSUGI_MAGIC) {
        LOG_ERROR("Invalid magic number in: %s", filename);
        goto fail;
    }
    dcb_read(tmp, &version, sizeof(uint32_t));
    if (version != BYTECODE_VERSION) {
        LOG_ERROR("%s: it is bytecode version %u and this Kintsugi only runs version %d; "
                  "compile its .pz again (if it is an installed script, install it again)",
                  filename, version, BYTECODE_VERSION);
        goto fail;
    }

    bcStruct = calloc(1, sizeof(BcStruct));
    if (!bcStruct) goto fail;
    bcStruct->filename = filename;
    bcStruct->header = KV_NULL;
    bcStruct->buffer_obj = KV_NULL;

    if (!dc_deserialize_any(tmp, &bcStruct->header) || !dc_is_dict(bcStruct->header)) {
        LOG_ERROR("Error al deserializar header");
        dc_release(bcStruct->header);
        free(bcStruct);
        bcStruct = NULL;
        goto fail;
    }

    // El resto es el bytecode
    size_t remaining = tmp->head - tmp->tail;
    bcStruct->buffer_obj = dc_buffer_new(remaining + 256);
    bcStruct->buffer = dc_buffer_ptr(bcStruct->buffer_obj);
    dcb_write(bcStruct->buffer, tmp->buffer + tmp->tail, remaining);
    bcStruct->buffer->tail = 0;
    dc_release(tmp_obj);

    char why[160];
    if (!bcVerify(bcStruct, why, sizeof why)) {
        LOG_ERROR("%s: invalid bytecode %s; compile the .pz again", filename, why);
        freeBcStruct(bcStruct);
        return NULL;
    }

    LOG_DEBUG("Bytecode deserializado: %s (%zu bytes)", filename, remaining);
    return bcStruct;

fail:
    dc_release(tmp_obj);
    return NULL;
}

BcStruct* deserializeBc(const char* filename) {
    if (!filename) return NULL;
    KValue tmp_obj = dc_buffer_new(2048);
    if (!dc_buffer_ptr(tmp_obj)) return NULL;
    if (!dc_buffer_read_file(tmp_obj, filename)) {
        LOG_ERROR("Could not read the file: %s", filename);
        dc_release(tmp_obj);
        return NULL;
    }
    BcStruct* bc = deserialize_buffer(tmp_obj, filename);
    // Las líneas para los errores, si el compilador dejó NOMBRE.kbc.map.
    if (bc && bc->buffer && !bc->debug)
        bc->debug = bcDebugLoad(bc->buffer->buffer, bc->buffer->head, filename);
    return bc;
}

BcStruct* deserializeBcMemory(const void* data, size_t len, const char* filename) {
    if (!data || !filename) return NULL;
    KValue tmp_obj = dc_buffer_new(len + 16);
    if (!dc_buffer_ptr(tmp_obj) || !dc_buffer_write(tmp_obj, data, len)) {
        dc_release(tmp_obj);
        return NULL;
    }
    return deserialize_buffer(tmp_obj, filename);
}
