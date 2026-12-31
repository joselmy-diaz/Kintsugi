/**
 * @file slow_paths.c
 * @brief Los caminos lentos del executor: lo que cada instrucción hace pocas
 *        veces (errores, tipos mezclados, lo que aún no está en su casilla) o
 *        lo que ya cuesta tanto que una llamada más no se nota.
 *
 * Fuera de línea a propósito: el bucle de instrucciones (executor.c) queda más
 * corto y con menos variables vivas. Si algo de aquí resulta ser frecuente,
 * mídelo (tests/rendimiento/ciclos.sh) antes de volver a meterlo en el bucle.
 */
#include "executor_internal.h"
#include "small_object.h"
#include "utils/string_utils.h"
#include "utils/num_cast.h"
#include "plugin_autoload.h"
#include "waiter.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- operandos y casillas

// Lee un operando serializado ([tipo][valor]); referencia nueva. Con
// BC_OPERAND_REF (tipo ya leído) sigue la distancia hasta el operando escrito
// antes y lo decodifica allí; el tail queda tras la referencia.
bool vm_read_operand(DcBuffer* buf, int8_t tipo, KValue* out) {
    if ((uint8_t)tipo != BC_OPERAND_REF) return dc_deserialize(buf, tipo, out);
    size_t start = buf->tail - 1;   // posición del byte de tipo de la referencia
    uint64_t distance;
    if (!dc_read_varint(buf, &distance) || distance == 0 || distance > start) return false;
    size_t end = buf->tail;
    size_t target = start - (size_t)distance;
    int8_t target_type = (int8_t)buf->buffer[target];
    if ((uint8_t)target_type == BC_OPERAND_REF) return false;
    buf->tail = target + 1;
    bool ok = dc_deserialize(buf, target_type, out);
    buf->tail = end;
    return ok;
}

// Igual, pero decodifica cada operando una sola vez: el bytecode no cambia
// mientras se ejecuta, así que el valor se guarda por su posición. Antes cada
// LOAD_VAR/STORE_VAR creaba (y soltaba) el nombre de la variable en cada
// vuelta de un bucle. Solo se guardan valores que nadie modifica: con
// only_scalars, un arreglo u objeto se decodifica cada vez (el programa se
// queda con él y podría cambiarlo).
bool vm_read_operand_cached(VM* vm, DcBuffer* buf, int8_t tipo, KValue* out,
                            bool only_scalars) {
    BcStruct* bc = vm->bytecode;
    size_t at = buf->tail;
    if (!bc->operands && buf->head > 0) {
        bc->operands = calloc(buf->head, sizeof *bc->operands);
        bc->operands_size = bc->operands ? buf->head : 0;
    }
    if (at >= bc->operands_size) return vm_read_operand(buf, tipo, out);

    BcOperand* slot = &bc->operands[at];
    if (slot->end) {
        *out = slot->value;
        dc_retain(*out);
        buf->tail = slot->end;
        return true;
    }
    if (!vm_read_operand(buf, tipo, out)) return false;
    if (only_scalars && (dc_is_array(*out) || dc_is_dict(*out))) return true;
    slot->value = *out;
    dc_retain(*out);
    slot->end = (uint32_t)buf->tail;
    return true;
}

BcFast* vm_fast_slot_alloc(VM* vm, size_t op_pc) {
    BcStruct* bc = vm->bytecode;
    if (!bc->fast && bc->buffer && bc->buffer->head > 0) {
        bc->fast = calloc(bc->buffer->head, sizeof *bc->fast);
        bc->fast_size = bc->fast ? bc->buffer->head : 0;
        if (op_pc < bc->fast_size) return &bc->fast[op_pc];
    }
    return NULL;
}

// Una casilla nueva en bc->cells (su número, desde 1), o 0 si no hay memoria.
static uint32_t cell_new(BcStruct* bc) {
    if (bc->cells_count == bc->cells_cap) {
        uint32_t cap = bc->cells_cap ? bc->cells_cap * 2 : 64;
        BcVarCell* grown = realloc(bc->cells, cap * sizeof *grown);
        if (!grown) return 0;
        bc->cells = grown;
        bc->cells_cap = cap;
    }
    return ++bc->cells_count;
}

void vm_var_cell_put(VM* vm, size_t at, KValue scope, const char* key) {
    BcStruct* bc = vm->bytecode;
    if (at >= bc->operands_size || !bc->operands[at].end || dc_is_frozen(scope)) return;
    KValue* cell = dc_dict_cell(scope, key);
    const uint32_t* epoch_at = dict_epoch_at(scope);
    if (!cell || !epoch_at) return;
    uint32_t c = bc->operands[at].cell;
    if (!c) {
        if (!(c = cell_new(bc))) return;
        bc->operands[at].cell = c;
    }
    bc->cells[c - 1] = (BcVarCell){ scope, *epoch_at, cell, epoch_at };
}

// Celda del campo `key` de un objeto para la instrucción fs (x.k, o.k = v):
// vale mientras sea el mismo objeto y su época no cambie. Los objetos
// congelados no se cachean (escribir en la celda se saltaría el candado).
void vm_field_cell_put(VM* vm, BcFast* fs, KValue dict, const char* key) {
    BcStruct* bc = vm->bytecode;
    if (dc_is_frozen(dict) || vm_hidden_field(dict, key)) return;
    KValue* cell = dc_dict_cell(dict, key);
    const uint32_t* epoch_at = dict_epoch_at(dict);
    if (!cell || !epoch_at) return;
    uint32_t c = fs->field;
    if (!c) {
        if (!(c = cell_new(bc))) return;
        fs->field = c;
    }
    bc->cells[c - 1] = (BcVarCell){ dict, *epoch_at, cell, epoch_at };
}

// Como vm_field_cell_put, para leer (x.k en LOAD_VAR): un objeto congelado
// también vale, porque esta celda nunca se escribe (SET_ITEM usa la suya).
void vm_field_cell_put_read(VM* vm, BcFast* fs, KValue dict, const char* key) {
    const uint32_t* epoch_at = dict_epoch_at(dict);
    if (!epoch_at || vm_hidden_field(dict, key)) return;
    KValue* cell = dc_dict_cell(dict, key);
    if (!cell) return;
    uint32_t c = fs->field;
    if (!c) {
        if (!(c = cell_new(vm->bytecode))) return;
        fs->field = c;
    }
    vm->bytecode->cells[c - 1] = (BcVarCell){ dict, *epoch_at, cell, epoch_at };
}

KValue* vm_field_miss(VM* vm, BcFast* fs, KValue value) {
    if (!dc_is_string(fs->value)) return NULL;
    const char* key = dc_string_chars(fs->value);
    KValue* field = small_field(value, key);
    if (field) return field;
    vm_field_cell_put_read(vm, fs, value, key);
    return fast_field_get(vm, fs, value);
}

// ---------------------------------------------------------------- errores ya dichos

// El último null que dejó en la pila un error ya dicho ("'x' is not defined"):
// llamarlo, x(), no lo repite con "cannot call null". Solo ese valor: otro null
// de la misma línea que se llame es otro error.
static _Thread_local struct { const VM* vm; size_t pc, sp, depth; } g_told;

void vm_told_null(const VM* vm) {
    if (vm->has_error) return;   // va a su catch: no se llegó a decir ni se llama
    g_told.vm = vm;
    g_told.pc = vm->pc;
    g_told.sp = vm->sp;
    g_told.depth = vm->call_depth;
}

// ¿El null que se llama ahora (ya fuera de la pila) es ese? Sin argumentos, la
// llamada (2 bytes) va justo detrás; con ellos, en la misma línea.
bool vm_null_was_told(VM* vm, bool no_args) {
    if (g_told.vm != vm || g_told.sp != vm->sp || g_told.depth != vm->call_depth || g_told.pc > vm->pc) return false;
    if (no_args || g_told.pc == vm->pc) return g_told.pc + 2 >= vm->pc;
    char load[320], call[320];
    return strcmp(vm_where(vm, g_told.pc - 1, load, sizeof load), vm_where(vm, vm->pc - 1, call, sizeof call)) == 0;
}

void vm_told_forget(void) { g_told.vm = NULL; }

// ---------------------------------------------------------------- variables

// Lo que LOAD_VAR encontró en root (módulos y nativas), por hilo: con la
// misma versión de root vale sin tomar su candado. Tomarlo, aunque sea para
// leer, escribe en una palabra que comparten todos los hilos: con muchos
// hilos llamando a math.* a la vez era lo que no dejaba escalar. Los valores
// de root son inmortales (nunca se liberan) y la versión sube con cada
// cambio, así que una entrada vieja no se usa. La clave se compara por su
// texto (el handle del string solo elige la casilla).
#define ROOT_CACHE_SIZE 64
#define ROOT_CACHE_NAME 32
typedef struct {
    uint32_t version;   // 0: vacía
    char     name[ROOT_CACHE_NAME];
    KValue   value;
} RootCacheEntry;
static _Thread_local RootCacheEntry root_cache[ROOT_CACHE_SIZE];

static inline RootCacheEntry* root_cache_slot(KValue key) {
    uint64_t bits = 0;
    memcpy(&bits, &key, sizeof key < sizeof bits ? sizeof key : sizeof bits);
    uint64_t h = bits * 0x9E3779B97F4A7C15ull;
    return &root_cache[h >> 58];   // 64 casillas
}

static inline bool root_cache_get(KValue key, const char* name, KValue* out) {
    RootCacheEntry* e = root_cache_slot(key);
    if (e->version != atomic_load_explicit(&root_version, memory_order_acquire) ||
        strcmp(e->name, name) != 0) {
        return false;
    }
    *out = e->value;
    return true;
}

// Con el candado de root tomado (la versión no cambia mientras tanto).
static inline void root_cache_put(KValue key, const char* name, KValue value) {
    size_t len = strlen(name);
    if (len >= ROOT_CACHE_NAME) return;
    RootCacheEntry* e = root_cache_slot(key);
    e->version = atomic_load_explicit(&root_version, memory_order_relaxed);
    memcpy(e->name, name, len + 1);
    e->value = value;
}

// Los campos de la ruta desde `from`: si falta uno, null. Prestado.
static KValue walk_path(KValue current, KValue path, uint32_t from) {
    uint32_t n = dc_array_len(path);
    for (uint32_t i = from; i < n && !kv_is_null(current); i++)
        current = vm_path_step(current, dc_array_get(path, i));
    return current;
}

// Ya se sabe dónde está el primer nombre (value): solo quedan los campos. Con
// uno o dos nombres, la próxima vez basta con su casilla (load_var_fast).
static KValue load_known(VM* vm, KValue value, KValue path, size_t path_at, BcFast* fs) {
    uint32_t n = dc_array_len(path);
    if (n == 1 && fs) {
        fs->value = KV_NULL;   // bytecode.c suelta value de cada casilla con end
        fs->cell = vm->bytecode->operands[path_at].cell;
        fs->end = (uint32_t)vm->pc;
    } else if (n == 2 && fs && dc_is_dict(value) && dc_is_string(dc_array_get(path, 1))) {
        // x.k: la celda de la variable y la del campo.
        KValue field_key = dc_array_get(path, 1);
        vm_field_cell_put_read(vm, fs, value, dc_string_chars(field_key));
        KValue* field = fs->field ? fast_field_get(vm, fs, value) : NULL;
        if (field) {
            // value = la clave del campo (con su referencia): con otro
            // objeto, el atajo la busca sin leer la ruta otra vez.
            if (!kv__identical(fs->value, field_key)) {
                KValue old_key = fs->end ? fs->value : KV_NULL;
                dc_retain(field_key);
                fs->value = field_key;
                dc_release(old_key);
            }
            fs->cell = vm->bytecode->operands[path_at].cell;
            fs->end = (uint32_t)vm->pc;
            return *field;
        }
    }
    return walk_path(value, path, 1);
}

// Una clave de un ámbito, aunque valga null.
static bool scope_get(KValue scope, const char* key, KValue* value) {
    if (!dc_is_dict(scope)) return false;
    *value = dc_dict_get(scope, key);
    return !kv_is_null(*value) || dc_dict_has(scope, key);
}

// Busca la ruta en el primer ámbito que tenga su primer nombre: locales de la
// función, globales del programa y root (módulos, funciones). Referencia
// nueva; false si no está en ninguno.
static bool find_path(VM* vm, KValue path, size_t path_at, KValue* out) {
    KValue name = dc_array_get(path, 0), value;
    const char* key = dc_is_string(name) ? dc_string_chars(name) : "";
    // Los locales y las globales son de esta VM: no necesitan candado.
    KValue scopes[2] = { vm->context, vm->globals };
    int count = kv__identical(vm->context, vm->globals) ? 1 : 2;
    for (int i = 0; i < count; i++) {
        if (!scope_get(scopes[i], key, &value)) continue;
        if (kv__identical(scopes[i], var_first_scope(vm))) vm_var_cell_put(vm, path_at, scopes[i], key);
        *out = walk_path(value, path, 1);
        dc_retain(*out);
        return true;
    }
    if (dc_is_string(name) && root_cache_get(name, key, &value)) {
        *out = walk_path(value, path, 1);
        dc_retain(*out);
        return true;
    }
    // root se recorre con el candado de lectura: otro hilo puede estar
    // insertando (vm_create, plugin_autoload) a la vez.
    pthread_rwlock_rdlock(&root_lock);
    bool found = scope_get(root, key, &value);
    if (found) {
        if (dc_is_string(name)) root_cache_put(name, key, value);
        *out = walk_path(value, path, 1);
        dc_retain(*out);
    }
    pthread_rwlock_unlock(&root_lock);
    return found;
}

// LOAD_VAR con el operando por leer: la primera vez, una ruta de más de un
// campo, un ámbito que no es el primero, root, un módulo por abrir... Deja
// apuntado en su casilla lo que valga para la próxima.
bool vm_load_var_slow(VM* vm, size_t op_pc) {
    DcBuffer* buf = vm->bytecode->buffer;
    int8_t tipo;
    if (!dcb_read(buf, &tipo, sizeof(int8_t))) return false;
    KValue path;
    bool path_owned;
    size_t path_at = buf->tail;
    if (!read_operand_ref(vm, buf, tipo, &path, &path_owned)) return false;
    vm->pc = buf->tail;
    if (!dc_is_array(path) || dc_array_len(path) == 0) {
        if (path_owned) dc_release(path);
        return false;
    }
    KValue value = KV_NULL;
    KValue* known = var_cell_get(vm, path_at);
    KValue name = dc_array_get(path, 0);
    if (known) {
        value = load_known(vm, *known, path, path_at, path_owned ? NULL : fast_slot(vm, op_pc));
        dc_retain(value);
    } else if (kv_is_true(name)) {
        // [true, campo...]: parte del valor que está en la cima del stack
        // (p. ej. x[0].nombre después de un índice).
        KValue from = vm_stack_pop(vm);
        value = walk_path(from, path, 1);
        dc_retain(value);
        dc_release(from);
    } else if (!find_path(vm, path, path_at, &value) &&
               // ¿Es un módulo de un plugin que aún no se ha abierto (fs...)?
               // Se abre sin el candado de root (lo toma para registrar) y se busca otra vez.
               !(dc_is_string(name) && plugin_autoload_module(dc_string_chars(name)) &&
                 find_path(vm, path, path_at, &value))) {
        // Una variable que no existe en ningún ámbito es un error (un campo
        // que falta, en cambio, vale null: config.x != undefined).
        VM_ERROR(vm->pc - 1, "'%s' is not defined (no variable or function has that name)",
                 dc_is_string(name) ? dc_string_chars(name) : "?");
        vm_told_null(vm);
    }
    LOG_DEBUG("[%04zu] LOAD_VAR [%s]", vm->pc, dc_is_string(name) ? dc_string_chars(name) : "?");
    if (path_owned) dc_release(path);
    // Cargar una función no la llama: eso lo hace OP_CALL. Así una función se
    // puede pasar como valor (p. ej. onClick={incrementar}).
    vm_stack_push(vm, value);
    return true;
}

bool vm_store_var_slow(VM* vm, size_t op_pc) {
    DcBuffer* buf = vm->bytecode->buffer;
    int8_t tipo;
    if (!dcb_read(buf, &tipo, sizeof(int8_t))) return false;
    KValue key;
    bool key_owned;
    size_t key_at = buf->tail;
    if (!read_operand_ref(vm, buf, tipo, &key, &key_owned)) return false;
    vm->pc = buf->tail;

    BcFast* fs = fast_slot(vm, op_pc);
    if (fs && !key_owned && var_cell_get(vm, key_at)) {
        // Ya se sabe dónde está: la próxima vez basta con la celda.
        fs->value = KV_NULL;   // bytecode.c suelta value de cada casilla con end
        fs->cell = vm->bytecode->operands[key_at].cell;
        fs->end = (uint32_t)vm->pc;
        return store_var_fast(vm, fs);
    }
    KValue value = vm_stack_pop(vm);
    const char* var_name = dc_is_string(key) ? dc_string_chars(key) : "";
    LOG_DEBUG("[%04zu] STORE_VAR [%s] = %u", vm->pc, var_name, kv_type(value));
    // Asignación: la local si existe; si no, la global si existe (así una
    // función cambia el estado del programa); si no, se crea en el ámbito actual.
    KValue globals = kv_is_null(vm->globals) ? vm->context : vm->globals;
    KValue target = vm->context, old;
    if (!kv__identical(target, globals) && !scope_get(target, var_name, &old) &&
        scope_get(globals, var_name, &old)) target = globals;
    // null también se guarda: `x = null` cambia la variable.
    if (kv_is_null(target)) target = vm_scope(vm);
    dc_dict_put(target, var_name, value);
    if (kv__identical(target, var_first_scope(vm)))
        vm_var_cell_put(vm, key_at, target, var_name);
    if (kv__identical(target, globals)) vm->state_version++;
    dc_release(value);
    if (key_owned) dc_release(key);
    return true;
}

bool vm_decl_var_slow(VM* vm, size_t op_pc) {
    DcBuffer* buf = vm->bytecode->buffer;
    int8_t tipo;
    if (!dcb_read(buf, &tipo, sizeof(int8_t))) return false;
    KValue key;
    bool key_owned;
    size_t key_at = buf->tail;
    if (!read_operand_ref(vm, buf, tipo, &key, &key_owned)) return false;
    vm->pc = buf->tail;

    KValue value = vm_stack_pop(vm);
    const char* var_name = dc_is_string(key) ? dc_string_chars(key) : "";
    LOG_DEBUG("[%04zu] DECL_VAR [%s] = %u", vm->pc, var_name, kv_type(value));
    // var/let/const: siempre en el ámbito actual (local dentro de una función).
    KValue scope = vm_scope(vm);
    dc_dict_put(scope, var_name, value);   // `var x = null` también declara
    KValue globals = kv_is_null(vm->globals) ? vm->context : vm->globals;
    if (kv__identical(vm->context, globals)) vm->state_version++;
    // La celda para la próxima vez (la misma que usan LOAD_VAR y STORE_VAR).
    if (kv__identical(scope, var_first_scope(vm))) {
        vm_var_cell_put(vm, key_at, scope, var_name);
        BcFast* fs = fast_slot(vm, op_pc);
        uint32_t c = key_at < vm->bytecode->operands_size ? vm->bytecode->operands[key_at].cell : 0;
        if (!key_owned && fs && c) {
            fs->value = KV_NULL;
            fs->cell = c;
            fs->end = (uint32_t)vm->pc;
        }
    }
    dc_release(value);
    if (key_owned) dc_release(key);
    return true;
}

// ---------------------------------------------------------------- aritmética

// "n" + 3 == "n3", "x" + 1.5 == "x1.5", "b" + true == "btrue"
static KValue concat(KValue a, KValue b) {
    char temp_a[KV_NUMBER_TEXT_MAX], temp_b[KV_NUMBER_TEXT_MAX];
    const char* str_a = dc_is_string(a) ? dc_string_chars(a) : temp_a;
    const char* str_b = dc_is_string(b) ? dc_string_chars(b) : temp_b;
    if (!dc_is_string(a)) vm_concat_text(a, temp_a, sizeof temp_a);
    if (!dc_is_string(b)) vm_concat_text(b, temp_b, sizeof temp_b);
    // Con el largo de cada texto: pueden llevar un byte 0.
    size_t len_a = dc_is_string(a) ? dc_string_len(a) : strlen(str_a);
    size_t len_b = dc_is_string(b) ? dc_string_len(b) : strlen(str_b);
    KValue result = dc_string_new_len(str_a, len_a);
    dc_string_append(result, str_b, len_b);
    return result;
}

// [1, 2] + [3] == [1, 2, 3] (arreglo nuevo; los originales no cambian)
static KValue join_arrays(KValue a, KValue b) {
    uint32_t na = dc_array_len(a), nb = dc_array_len(b);
    KValue result = dc_array_new(na + nb);
    for (uint32_t i = 0; i < na; i++) dc_array_push(result, dc_array_get(a, i));
    for (uint32_t i = 0; i < nb; i++) dc_array_push(result, dc_array_get(b, i));
    return result;
}

KValue vm_add_slow(KValue a, KValue b) {
    KValue result;
    if (dc_is_array(a) && dc_is_array(b)) result = join_arrays(a, b);
    else if (kv_is_null(a) || kv_is_null(b)) result = KV_NULL;
    else if (dc_is_string(a) || dc_is_string(b)) result = concat(a, b);
    else return vm_arith_slow(a, b, OP_ADD);
    dc_release(a);
    dc_release(b);
    return result;
}

KValue vm_arith_slow(KValue a, KValue b, uint8_t op) {
    KValue result = kv_is_null(a) || kv_is_null(b) ? KV_NULL : vm_math(a, b, op);
    dc_release(a);
    dc_release(b);
    return result;
}

// Como math.pow: lo que no es un número cuenta como 0.
KValue vm_pow_slow(KValue a, KValue b) {
    KValue result = kv_num_value(pow(kv_number_or(a, 0.0), kv_number_or(b, 0.0)));
    dc_release(a);
    dc_release(b);
    return result;
}

KValue vm_mod_slow(VM* vm, KValue a, KValue b) {
    KValue result = KV_NULL;
    if (!kv_is_null(a) && !kv_is_null(b)) {
        bool ints = kv_is_int(a) && kv_is_int(b);
        int64_t divisor = ints ? kv_to_int64(b) : 0;
        double b_num = ints ? 0.0 : kv_to_number(b);
        if (ints ? divisor == 0 : b_num == 0.0) {
            VM_ERROR(vm->pc - 1, "Division by zero");
            vm->running = false;
        } else if (ints) {
            result = kv_int(divisor == -1 ? 0 : kv_to_int64(a) % divisor);
        } else {
            // Con decimales, como JavaScript: 2.75 % 1 == 0.75.
            double r = fmod(kv_to_number(a), b_num);
            result = kv_num_is_safe_int(r) ? kv_int((int64_t)r) : kv_double(r);
        }
    }
    dc_release(a);
    dc_release(b);
    return result;
}

// Dos textos (su orden contra 0) o números. Con null, false.
KValue vm_compare_slow(KValue a, KValue b, uint8_t op) {
    double x = 0, y = 0;
    bool comparable = true;
    if (dc_is_string(a) && dc_is_string(b)) {
        x = vm_string_compare(a, b);
    } else if (kv_is_null(a) || kv_is_null(b)) {
        comparable = false;
    } else {
        x = kv_to_number(a);
        y = kv_to_number(b);
    }
    dc_release(a);
    dc_release(b);
    if (!comparable) return KV_FALSE;
    return vm_bool(op == OP_LT ? x < y : op == OP_GT ? x > y : op == OP_LTE ? x <= y : x >= y);
}

// ---------------------------------------------------------------- arreglos y objetos

// Los `count` valores de la cima, el primero más abajo, sin sacarlos (los
// saca drop_values). NULL si no los hay: el bytecode está mal.
static KValue* top_values(VM* vm, size_t count) {
    return vm->sp >= count ? &vm->stack[vm->sp - count] : NULL;
}

// Los saca de la pila: su referencia ya es de otro.
static void drop_values(VM* vm, size_t count) {
    for (size_t i = 0; i < count; i++) vm->stack[--vm->sp] = KV_NULL;
}

// Un byte tras el opcode: cuántos valores.
static bool read_count(VM* vm, uint8_t* count) {
    DcBuffer* buf = vm->bytecode->buffer;
    if (!dcb_read(buf, count, sizeof *count)) return false;
    vm->pc = buf->tail;
    return true;
}

bool vm_make_array(VM* vm) {
    uint8_t count;
    if (!read_count(vm, &count)) return false;
    KValue* values = top_values(vm, count);
    if (!values) return false;
    KValue array = dc_array_new(count);
    for (int i = 0; i < count; i++) {
        if (!kv_is_null(values[i])) dc_array_push(array, values[i]);
        dc_release(values[i]);
    }
    drop_values(vm, count);
    vm_stack_push(vm, array);
    return true;
}

// La forma del MAKE_OBJECT de op_pc, que se prepara la primera vez. NULL si estos
// pares no van con ella (otras claves, un null: ese campo no se crea) o no la hay.
static BcShape* object_shape(VM* vm, size_t op_pc, const KValue* pairs, uint8_t count) {
    BcStruct* bc = vm->bytecode;
    BcFast* fs = count && count <= DC_TREE_SMALL ? fast_slot(vm, op_pc) : NULL;
    if (!fs) return NULL;
    if (!fs->field) {
        if (bc->shapes_count == bc->shapes_cap) {
            uint32_t cap = bc->shapes_cap ? bc->shapes_cap * 2 : 8;
            BcShape* grown = realloc(bc->shapes, cap * sizeof *grown);
            if (!grown) return NULL;
            bc->shapes = grown;
            bc->shapes_cap = cap;
        }
        BcShape* made = &bc->shapes[bc->shapes_count];
        const char* names[DC_TREE_SMALL];
        bool text = true;
        for (int i = 0; i < count; i++) {
            text = text && dc_is_string(pairs[2 * i]);
            names[i] = dc_string_chars(pairs[2 * i]);
        }
        if (!text) made->shape.count = 0;
        else if (dc_tree_shape(&made->shape, names, count))
            for (int i = 0; i < count; i++) { made->keys[i] = pairs[2 * i]; dc_retain(made->keys[i]); }
        fs->field = ++bc->shapes_count;
    }
    BcShape* known = &bc->shapes[fs->field - 1];
    if (known->shape.count != count) return NULL;
    for (int i = 0; i < count; i++) {
        KValue key = pairs[2 * i];
        if (kv_is_null(pairs[2 * i + 1])) return NULL;
        if (kv__identical(known->keys[i], key)) continue;
        if (!dc_is_string(key) || strcmp(dc_string_chars(key), dc_string_chars(known->keys[i])) != 0) return NULL;
        // El mismo texto en otro objeto (el JIT tiene su copia de las constantes):
        // se recuerda ese, para no comparar letras la próxima vez.
        dc_retain(key);
        dc_release(known->keys[i]);
        known->keys[i] = key;
    }
    return known;
}

bool vm_make_object(VM* vm) {
    uint8_t count;
    if (!read_count(vm, &count)) return false;
    KValue* pairs = top_values(vm, 2 * (size_t)count);   // clave, valor, clave...
    if (!pairs) return false;
    BcShape* known = object_shape(vm, vm->pc - 2, pairs, count);
    if (known) {
        KValue object = dc_tree_of_shape(&known->shape, pairs + 1, 2);
        if (!kv_is_null(object)) {   // se quedó con los valores
            for (int i = 0; i < count; i++) dc_release(pairs[2 * i]);
            drop_values(vm, 2 * (size_t)count);
            vm_stack_push(vm, object);
            return true;
        }
    }
    KValue object = dc_tree_new();
    for (int i = 0; i < count; i++) {
        KValue key = pairs[2 * i], value = pairs[2 * i + 1];
        if (dc_is_string(key) && !kv_is_null(value)) dc_dict_put(object, dc_string_chars(key), value);
        dc_release(key);
        dc_release(value);
    }
    drop_values(vm, 2 * (size_t)count);
    vm_stack_push(vm, object);
    return true;
}

void vm_set_item_slow(VM* vm, BcFast* fs, KValue container, KValue key, KValue value) {
    if (dc_is_array(container) && kv_is_number(key)) {
        int64_t index = kv_to_int64(key);   // satura: a[1e300] = v no es UB
        uint32_t size = dc_array_len(container);
        if (index >= 0 && index < (int64_t)size) dc_array_set(container, index, value);
        else if (index == (int64_t)size) dc_array_push(container, value);
        else VM_ERROR(vm->pc - 1, "index %lld is outside the array (it has %u items; use push to add one)", (long long)index, size);
    } else if (dc_is_dict(container) && dc_is_string(key) && vm_hidden_field(container, dc_string_chars(key))) {
        VM_ERROR(vm->pc - 1, "cannot change '%s' of a function", dc_string_chars(key));
    } else if (dc_is_dict(container) && dc_is_string(key)) {
        dc_dict_put(container, dc_string_chars(key), value);
        if (fs) {
            // Para la próxima vez: la clave (si es otra) y la celda del campo.
            if (!kv__identical(fs->value, key)) {
                KValue old_key = fs->end ? fs->value : KV_NULL;
                dc_retain(key);
                fs->value = key;
                fs->end = (uint32_t)vm->pc;   // bytecode.c suelta value si end != 0
                dc_release(old_key);
            }
            vm_field_cell_put(vm, fs, container, dc_string_chars(key));
        }
    } else {
        VM_ERROR(vm->pc - 1, "cannot assign into %s",
                  dc_kind_name(container));
    }
    vm->state_version++;   // una ventana vuelve a dibujar si cambió el estado
    LOG_DEBUG("[%04zu] SET_ITEM", vm->pc - 1);
    dc_release(value);
    dc_release(key);
    dc_release(container);
}

KValue vm_get_index_slow(VM* vm, KValue container, KValue index, bool or_null) {
    KValue element = KV_NULL;
    if (kv_is_null(container) || kv_is_null(index)) {
        VM_ERROR(vm->pc - 1, "cannot read %s", kv_is_null(container) ? "[ ] of null" : "an item with a null index");
    } else if (dc_is_dict(container) && dc_is_string(index)) {
        // objeto["clave"] (y o.clave += v): null si no está.
        element = vm_field_get(container, dc_string_chars(index));
        dc_retain(element);
    } else if (dc_is_string(container) && kv_is_number(index)) {
        // "año"[1]: el carácter (no el byte), como a.slice(1, 2).
        int64_t i = kv_to_int64(index);
        element = vm_string_at(container, i);
        if (kv_is_null(element) && !or_null)
            VM_ERROR(vm->pc - 1, "index %lld is outside the text (it has %lld characters)",
                     (long long)i, (long long)vm_string_length(container));
    } else if (!dc_is_array(container)) {
        VM_ERROR(vm->pc - 1, "cannot use [ ] on %s", dc_kind_name(container));
    } else {
        int64_t i = kv_to_int64(index);   // satura: a[1e300] no es UB
        uint32_t size = dc_array_len(container);
        if (i >= 0 && i < (int64_t)size) {
            element = dc_array_get(container, i);
            dc_retain(element);
        } else if (!or_null) {   // a[i] ?? b y a[i]?.b: null, sin error
            VM_ERROR(vm->pc - 1, "index %lld is outside the array (it has %u items)", (long long)i, size);
        }
    }
    dc_release(container);
    dc_release(index);
    return element;
}

// ---------------------------------------------------------------- for, funciones y closures

// OP_ITER sobre un objeto: junta sus claves en un array.
typedef struct { KValue object, items; } IterKeys;
static bool vm_iter_collect_key(const char* key, KValue value, void* ud) {
    (void)value;
    IterKeys* keys = ud;
    if (vm_hidden_field(keys->object, key)) return true;
    KValue name = dc_string_new(key);
    dc_array_push(keys->items, name);
    dc_release(name);
    return true;
}

KValue vm_iter_items(VM* vm, KValue value) {
    KValue items = dc_array_new(8);
    if (dc_is_dict(value)) {
        IterKeys keys = { value, items };
        dc_dict_foreach(value, vm_iter_collect_key, &keys);
    } else if (dc_is_string(value)) {
        vm_string_chars(value, items);   // por caracteres UTF-8 ("ñ" es uno solo)
    } else if (kv_is_int(value) && kv_to_int64(value) > 0) {
        int64_t n = kv_to_int64(value);
        for (int64_t k = 0; k < n; k++) dc_array_push(items, kv_int(k));
    } else if (!kv_is_int(value)) {
        VM_ERROR(vm->pc - 1, "for: cannot iterate over a value of type %s", dc_kind_name(value));
    }
    dc_release(value);
    return items;
}

bool vm_add_functions(VM* vm) {
    DcBuffer* buf = vm->bytecode->buffer;
    // Primero se lee toda la tabla: los cuerpos se cuentan desde su final.
    uint16_t count;
    if (!dcb_read(buf, &count, sizeof count)) return false;
    if (vm->function_count + count > vm->function_cap) {
        uint32_t cap = vm->function_cap ? vm->function_cap : 16;
        while (cap < vm->function_count + count) cap *= 2;
        KValue* grown = realloc(vm->functions, cap * sizeof *grown);
        if (!grown) return false;
        vm->functions = grown;
        vm->function_cap = cap;
    }
    uint32_t first = vm->function_count;
    KValue names[count ? count : 1];
    bc_jump_t rel[count ? count : 1];
    uint8_t params[count ? count : 1];
    bool ok = true;
    for (uint16_t i = 0; i < count; i++) {
        uint8_t flags = 0;
        names[i] = KV_NULL;
        ok = ok && dcb_read(buf, &rel[i], BC_JUMP_SIZE) && dcb_read(buf, &params[i], 1) &&
             dcb_read(buf, &flags, 1);
        if (ok && (flags & 1)) {
            int8_t ntipo;
            ok = dcb_read(buf, &ntipo, 1) && vm_read_operand(buf, ntipo, &names[i]);
        }
    }
    vm->pc = buf->tail;
    if (ok) {
        // Con locales por posición los parámetros no necesitan nombre.
        const char* empty[256];
        for (int i = 0; i < 256; i++) empty[i] = "";
        KValue globals = kv_is_null(vm->globals) ? vm->context : vm->globals;
        for (uint16_t i = 0; i < count; i++) {
            size_t body = (size_t)((int64_t)vm->pc + rel[i]);
            KValue fn = dc_user_function_new(body, params[i], empty);
            vm->functions[first + i] = fn;   // la referencia es de la tabla
            if (dc_is_string(names[i]) && dc_is_dict(globals))
                dc_dict_put(globals, dc_string_chars(names[i]), fn);
        }
        vm->function_count = first + count;
    }
    for (uint16_t i = 0; i < count; i++) dc_release(names[i]);
    if (!ok) return false;
    return true;
}

bool vm_make_closure(VM* vm) {
    // [IDX_u16][N_u8][SLOT_u16 x N]; los N valores capturados están en el stack.
    DcBuffer* buf = vm->bytecode->buffer;
    uint16_t idx, slots[256];
    uint8_t count;
    if (!dcb_read(buf, &idx, sizeof idx) || !dcb_read(buf, &count, 1) ||
        !dcb_read(buf, slots, (size_t)count * sizeof slots[0])) return false;
    vm->pc = buf->tail;
    if (idx >= vm->function_count) {
        VM_ERROR(vm->pc - 1, "CLOSURE %u: there is no such function", idx);
        return false;
    }
    KValue* values = top_values(vm, count);
    if (!values) return false;
    KValue env = dc_array_new((size_t)count * 2);
    if (kv_is_null(env)) return false;
    DcArray* cells = arena_get_unchecked(env);
    for (int i = 0; i < count; i++) {
        cells->items[2 * i] = kv_int(slots[i]);
        cells->items[2 * i + 1] = values[i];   // la referencia pasa
    }
    cells->length = (uint32_t)count * 2;
    drop_values(vm, count);
    static _Thread_local DcTreeShape shape;
    if (!shape.count) dc_tree_shape(&shape, (const char* const[]){ "__call", "__env" }, 2);
    KValue parts[2] = { vm->functions[idx], env };
    dc_retain(parts[0]);
    KValue closure = dc_tree_of_shape(&shape, parts, 1);
    if (kv_is_null(closure)) { dc_release(parts[0]); dc_release(env); return false; }
    vm_stack_push(vm, closure);
    return true;
}

// ---------------------------------------------------------------- llamadas

void vm_no_method(VM* vm, KValue self, const char* method) {
    // Con la información de depuración se dice qué era: "texto is null".
    const char* what = vm->bytecode ? bcDebugNameAt(vm->bytecode->debug, vm->pc) : NULL;
    if (what && kv_is_null(self))
        VM_ERROR(vm->pc - 1, "'%s' is null, so it has no method '%s' (check where '%s' got its value)",
                 what, method, what);
    else if (what)
        VM_ERROR(vm->pc - 1, "'%s' is %s %s, which has no method '%s'", what,
                 strchr("aeiou", dc_kind_name(self)[0]) ? "an" : "a", dc_kind_name(self), method);
    else
        VM_ERROR(vm->pc - 1, "%s has no method '%s'", dc_kind_name(self), method);
    vm_told_null(vm);
}

void vm_not_callable(VM* vm, KValue func, bool no_args) {
    // nada() tras "'nada' is not defined": ya se dijo.
    if (!kv_is_null(func) || !vm_null_was_told(vm, no_args))
        VM_ERROR(vm->pc - 1, "cannot call %s%s: it is not a function",
                 kv_is_null(func) ? "" : "a ", kv_is_null(func) ? "null" : dc_kind_name(func));
    vm_told_forget();
}

// Saca `count` valores de la pila y abre los arreglos que marca `map`. Da los
// argumentos (con su referencia) en `small` (256) si son 255 o menos; si no,
// en memoria nueva (free). NULL si no hay memoria.
static KValue* pop_spread(VM* vm, uint8_t count, const uint8_t* map, KValue* small, size_t* argc) {
    KValue values[256];
    size_t total = 0;
    #define SPREADS(i) ((map[(i) / 8] >> ((i) % 8) & 1) && dc_is_array(values[i]))
    for (int i = count - 1; i >= 0; i--) {
        values[i] = vm_stack_pop(vm);
        total += SPREADS(i) ? dc_array_len(values[i]) : 1;
    }
    KValue* args = total <= 255 ? small : malloc(total * sizeof *args);
    size_t n = 0;
    for (int i = 0; i < count; i++) {
        if (!args) {
            dc_release(values[i]);
        } else if (SPREADS(i)) {
            uint32_t len = dc_array_len(values[i]);
            for (uint32_t k = 0; k < len; k++) {
                args[n] = dc_array_get(values[i], k);
                dc_retain(args[n++]);
            }
            dc_release(values[i]);
        } else {
            args[n++] = values[i];
        }
    }
    #undef SPREADS
    *argc = n;
    return args;
}

// Los argumentos `args` (más de 255, en memoria nueva) para llamar a func: una
// función del programa tiene 255 parámetros como mucho (los demás se pierden)
// y se quedan en `small`; una nativa los recibe todos en el arreglo *many.
// Suelta `args`; false (y nada que soltar) si no hay memoria.
static bool fit_args(VM* vm, KValue func, KValue* args, size_t* argc, KValue* small, KValue* many) {
    size_t keep = 255;
    bool ok = true;
    if (vm_is_native(func)) {
        keep = 0;
        *many = dc_array_new(*argc);
        ok = dc_is_array(*many);
        for (size_t i = 0; i < *argc && ok; i++) ok = dc_array_push(*many, args[i]);
    }
    for (size_t i = keep; i < *argc; i++) dc_release(args[i]);
    memcpy(small, args, keep * sizeof *args);
    free(args);
    *argc = keep;
    if (ok) return true;
    // Sin memoria para todos no se llama: una nativa que borra o escribe no
    // puede recibir solo una parte.
    VM_ERROR(vm->pc - 1, "not enough memory for the arguments of this call");
    dc_release(*many);
    *many = KV_NULL;
    return false;
}

SpreadCall vm_spread_args(VM* vm, bool is_method, KValue* small, uint8_t* argc, KValue* many, KValue* func) {
    DcBuffer* buf = vm->bytecode->buffer;
    KValue name = KV_NULL;
    bool name_owned = false;
    if (is_method) {
        int8_t tipo;
        if (!dcb_read(buf, &tipo, sizeof(int8_t))) return SPREAD_BAD;
        if (!read_operand_ref(vm, buf, tipo, &name, &name_owned)) return SPREAD_BAD;
    }
    uint8_t count, map[VM_SPREAD_BYTES(255)];
    if (!dcb_read(buf, &count, 1) || !dcb_read(buf, map, VM_SPREAD_BYTES(count)) ||
        (is_method && !dc_is_string(name))) {
        if (name_owned) dc_release(name);
        return SPREAD_BAD;
    }
    vm->pc = buf->tail;
    *many = KV_NULL;
    size_t n = 0;
    KValue* args = pop_spread(vm, count, map, small, &n);
    KValue result = KV_NULL;
    *func = vm_stack_pop(vm);
    bool done = false;
    if (!args) {
        VM_ERROR(vm->pc - 1, "not enough memory for the arguments of this call");
        dc_release(*func);
        done = true;
    } else if (is_method) {
        KValue self = *func;
        done = call_method(vm, self, name, args, n, &result, func);
    }
    if (name_owned) dc_release(name);
    if (!done && args != small) {
        if (!fit_args(vm, *func, args, &n, small, many)) {
            dc_release(*func);
            done = true;
        }
        args = small;
    }
    if (done) {
        for (size_t i = 0; i < n; i++) dc_release(args[i]);
        if (args != small) free(args);
        vm_stack_push(vm, result);
    }
    *argc = (uint8_t)n;
    return done ? SPREAD_DONE : SPREAD_CALL;
}

// ---------------------------------------------------------------- await

// Cambia el waiter de la cima de la pila por su resultado (null si se
// canceló) y suelta vm->awaited. Lo usan AWAIT y las esperas automáticas.
void vm_await_take_result(VM* vm) {
    if (!kv_is_null(vm->awaited)) {
        dc_release(vm->awaited);
        vm->awaited = KV_NULL;
    }
    if (vm->sp == 0) return;
    KValue w = vm->stack[vm->sp - 1];
    if (!waiter_is_waiter(w)) return;
    if (!waiter_is_done(w)) waiter_wait(w, -1);
    vm_stack_pop(vm);
    // Llega compartido y congelado: una copia propia que el script puede cambiar.
    KValue shared = waiter_result(w);
    KValue result = vm_local_copy(shared);
    dc_release(shared);
    dc_release(w);
    vm_stack_push(vm, result);
    // Lo que se esperaba trae datos de fuera (un módulo, daemon.wait...): la
    // ventana los vuelve a leer aunque no cambie ninguna variable.
    vm_state_changed(vm);
}

// Suspende la VM sobre el waiter de la cima (pendiente). false si no puede
// (no corre en el scheduler o ya terminó): entonces se espera en el sitio.
static bool await_suspend(VM* vm, KValue awaited) {
    if (!waiter_await_begin(awaited, vm)) return false;
    if (!kv__identical(vm->awaited, awaited)) {
        dc_retain(awaited);
        dc_release(vm->awaited);
        vm->awaited = awaited;
    }
    return true;
}

// ¿Se puede parar aquí en vez de esperar en el sitio? En el scheduler, la
// VM se suspende; en la base de una tarea (vm_call_task), la función se
// para (task_yield) y vm_call_task se la lleva.
bool vm_await_pause(VM* vm, KValue awaited, size_t base_depth) {
    if (base_depth == VM_NO_DEPTH) return vm->can_suspend && await_suspend(vm, awaited);
    if (base_depth != vm->task_base) return false;
    vm->task_yield = true;
    return true;
}
