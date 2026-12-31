/**
 * @file executor_internal.h
 * @brief Lo que comparten el executor, sus caminos lentos y el JIT: la pila en
 *        línea, las casillas de cada instrucción (BcFast) y las cuentas con
 *        números inmediatos.
 *
 * Solo para src/engine y src/jit. Lo que está aquí va en línea dentro del
 * bucle de instrucciones; lo poco frecuente, en slow_paths.c.
 */
#ifndef KINTSUGI_EXECUTOR_INTERNAL_H
#define KINTSUGI_EXECUTOR_INTERNAL_H

#include <math.h>
#include "VMInstruction.h"
#include "bytecode.h"
#include "logging.h"
#include <string.h>
#include "utils/num_cast.h"

#define VM_HOT static inline __attribute__((always_inline))

// Los números, booleanos y null van dentro del KValue y no tienen contador de
// referencias: retain/release no hacen nada con ellos. Comprobarlo aquí evita
// una llamada a función por cada valor que entra o sale del stack.
static inline void vm_retain_fast(KValue v)  { if (kv_is_handle(v)) dc_retain(v); }
static inline void vm_release_fast(KValue v) { if (kv_is_handle(v)) dc_release(v); }
#define dc_retain(v)  vm_retain_fast(v)
#define dc_release(v) vm_release_fast(v)

// LOG_DEBUG de DataCore llama siempre a vm_log_internal y evalúa sus
// argumentos, aunque el nivel no lo muestre: en el bucle de instrucciones
// eso cuesta. Aquí se mira el nivel antes.
#undef LOG_DEBUG
#define LOG_DEBUG(...)                                                        \
    do {                                                                      \
        if (log_get_level() <= LOG_LEVEL_DEBUG)                               \
            vm_log_internal(LOG_LEVEL_DEBUG, __FILE__, __LINE__, __VA_ARGS__); \
    } while (0)

// Un error del programa con su sitio (errors.c): "app.pz:12: ..." con
// información de depuración, "[0042] ..." sin ella. pc: cualquier byte de la
// instrucción. Dentro de un try va a su catch.
#define VM_ERROR(pc, ...) vm_error(vm, (pc), __VA_ARGS__)

static inline KValue vm_bool(bool b) { return b ? KV_TRUE : KV_FALSE; }

// push/pop en línea (fase 1 del JIT): el caso normal sin llamar a core.c;
// crecer el stack o sacar de uno vacío sigue en vm_stack_push/vm_stack_pop.
static inline void vm_push_fast(VM* vm, KValue value) {
    if (__builtin_expect(vm->sp < vm->stack_capacity, 1)) {
        vm->stack[vm->sp++] = value;
        return;
    }
    vm_stack_push(vm, value);
}
static inline KValue vm_pop_fast(VM* vm) {
    if (__builtin_expect(vm->sp > 0, 1)) {
        KValue value = vm->stack[--vm->sp];
        vm->stack[vm->sp] = KV_NULL;
        return value;
    }
    return vm_stack_pop(vm);
}
#define vm_stack_push(vm, v) vm_push_fast((vm), (v))
#define vm_stack_pop(vm)     vm_pop_fast(vm)

// ---------------------------------------------------------------- slow_paths.c

// Lo que no son dos números inmediatos. Sueltan a y b; referencia nueva (null
// si no hay resultado: un error ya dicho, o null con cualquier cosa).
KValue vm_add_slow(KValue a, KValue b);
KValue vm_arith_slow(KValue a, KValue b, uint8_t op);
KValue vm_pow_slow(KValue a, KValue b);
KValue vm_mod_slow(VM* vm, KValue a, KValue b);
KValue vm_compare_slow(KValue a, KValue b, uint8_t op);

// Con el pc tras el opcode, que está en op_pc. false: el bytecode está mal.
bool vm_load_var_slow(VM* vm, size_t op_pc);
bool vm_store_var_slow(VM* vm, size_t op_pc);
bool vm_decl_var_slow(VM* vm, size_t op_pc);

// Leen sus operandos y hacen la instrucción entera. false: el bytecode está mal.
bool vm_make_array(VM* vm);
bool vm_make_object(VM* vm);
bool vm_add_functions(VM* vm);
bool vm_make_closure(VM* vm);
// container[key] = value y container[index]: sueltan lo que reciben.
void   vm_set_item_slow(VM* vm, BcFast* fs, KValue container, KValue key, KValue value);
KValue vm_get_index_slow(VM* vm, KValue container, KValue index, bool or_null);
/** Lo que recorre for-in de lo que no es un arreglo (lo suelta). */
KValue vm_iter_items(VM* vm, KValue value);

// El null que deja en la pila un error ya dicho: llamarlo no lo repite.
void vm_told_null(const VM* vm);
bool vm_null_was_told(VM* vm, bool no_args);
void vm_told_forget(void);

// Llamadas que no se pueden hacer: dicen el error (sin soltar nada).
void vm_no_method(VM* vm, KValue self, const char* method) __attribute__((cold));
void vm_not_callable(VM* vm, KValue func, bool no_args) __attribute__((cold));
typedef enum {
    SPREAD_BAD,    // el bytecode está mal
    SPREAD_DONE,   // ya está hecha (un método de la VM, o un error dicho): su resultado, en la pila
    SPREAD_CALL,   // falta llamar a *func
} SpreadCall;
/**
 * CALL_SPREAD y CALL_METHOD_SPREAD hasta la llamada: *func, a quién llamar, y
 * sus argumentos en small[0..*argc) (256 sitios) o, si no caben y es nativa,
 * en el arreglo *many (si no, null).
 */
SpreadCall vm_spread_args(VM* vm, bool is_method, KValue* small, uint8_t* argc, KValue* many, KValue* func);

// await y las esperas automáticas.
void vm_await_take_result(VM* vm);
bool vm_await_pause(VM* vm, KValue awaited, size_t base_depth);

// Operandos del bytecode (ver los comentarios de cada una en slow_paths.c).
bool vm_read_operand(DcBuffer* buf, int8_t tipo, KValue* out);
bool vm_read_operand_cached(VM* vm, DcBuffer* buf, int8_t tipo, KValue* out, bool only_scalars);
// Guardan dónde está una variable o un campo para la próxima vez.
void vm_var_cell_put(VM* vm, size_t at, KValue scope, const char* key);
void vm_field_cell_put(VM* vm, BcFast* fs, KValue dict, const char* key);
void vm_field_cell_put_read(VM* vm, BcFast* fs, KValue dict, const char* key);
/** Las casillas de un bytecode, la primera vez; NULL si op_pc no cabe. */
BcFast* vm_fast_slot_alloc(VM* vm, size_t op_pc) __attribute__((cold));

// ---------------------------------------------------------------- números y verdad

// Un número inmediato (entero o decimal, sin caja) como double. Los
// inmediatos no llevan referencia: no hace falta soltarlos.
static inline bool imm_number(KValue v, double* out) {
    if (kv__is_imm_double(v)) { *out = kv__imm_double_get(v); return true; }
    if (kv__is_imm_int(v)) { *out = (double)kv__imm_int_get(v); return true; }
    return false;
}

// Aritmética y comparaciones de dos números inmediatos (+, -, *, /, %, **, <...):
// lo hacen igual el executor (con op conocido al compilar, así que solo queda
// su caso) y el JIT (vm_jit_numbers). false si no lo son, o al dividir por 0.
VM_HOT bool vm_numbers(KValue a, KValue b, uint8_t op, KValue* out) {
    if (kv__is_imm_int(a) && kv__is_imm_int(b)) {
        // 48 bits: la suma y la resta caben en int64 (kv_int las guarda en
        // caja si pasan de 48) y comparar da lo mismo que con double.
        int64_t x = kv__imm_int_get(a), y = kv__imm_int_get(b);
        switch (op) {
        case OP_ADD: *out = kv_int(x + y); return true;
        case OP_SUB: *out = kv_int(x - y); return true;
        case OP_MUL: *out = vm_math(a, b, OP_MUL); return true;
        case OP_DIV: if (y == 0) return false; *out = vm_math(a, b, OP_DIV); return true;
        case OP_MOD: if (y == 0) return false; *out = kv_int(y == -1 ? 0 : x % y); return true;
        case OP_POW: *out = kv_num_value(pow((double)x, (double)y)); return true;
        case OP_LT:  *out = vm_bool(x <  y); return true;
        case OP_GT:  *out = vm_bool(x >  y); return true;
        case OP_LTE: *out = vm_bool(x <= y); return true;
        case OP_GTE: *out = vm_bool(x >= y); return true;
        default: return false;
        }
    }
    double x, y;
    if (op == OP_MOD || !imm_number(a, &x) || !imm_number(b, &y)) return false;
    switch (op) {
    case OP_ADD: *out = kv_double(x + y); return true;
    case OP_SUB: *out = kv_double(x - y); return true;
    case OP_MUL: *out = kv_double(x * y); return true;
    case OP_DIV: if (y == 0.0) return false; *out = kv_double(x / y); return true;
    case OP_POW: *out = kv_num_value(pow(x, y)); return true;
    case OP_LT:  *out = vm_bool(x <  y); return true;
    case OP_GT:  *out = vm_bool(x >  y); return true;
    case OP_LTE: *out = vm_bool(x <= y); return true;
    case OP_GTE: *out = vm_bool(x >= y); return true;
    default: return false;
    }
}

// vm_truthy sin llamarla con un booleano: lo que da una comparación.
VM_HOT bool vm_truthy_fast(KValue v) {
    return kv_is_true(v) ? true : kv_is_false(v) ? false : vm_truthy(v);
}

// ---------------------------------------------------------------- casillas

// Instrucción ya decodificada (fase 1 del JIT, docs/implementation/jit.md),
// por la posición de su opcode (BcFast). end = pc de la instrucción
// siguiente (0 = sin decodificar); value = constante con su propia
// referencia (PUSH_OBJ); cell = celda de la variable (LOAD_VAR y STORE_VAR
// de un nombre solo). El bytecode no cambia mientras se ejecuta: la shell
// solo añade al final (más allá de fast_size no hay casillas) y recargar
// crea otra VM.
VM_HOT BcFast* fast_slot(VM* vm, size_t op_pc) {
    BcStruct* bc = vm->bytecode;
    if (__builtin_expect(op_pc < bc->fast_size, 1)) return &bc->fast[op_pc];
    return vm_fast_slot_alloc(vm, op_pc);
}

// Posición de una local del marco actual, o NULL si no hay (fuera de una
// función o índice fuera de rango).
static inline KValue* vm_local_slot(VM* vm, uint16_t idx) {
    if (vm->call_depth == 0) return NULL;
    CallFrame* f = &vm->call_stack[vm->call_depth - 1];
    if (idx >= f->nlocals) return NULL;
    return &vm->locals[f->locals_base + idx];
}

// Caché de dónde está cada variable (por la posición de su nombre en el
// bytecode). Solo para el primer ámbito que se busca, si es de esta VM: las
// locales por nombre, o las globales cuando la función no tiene tabla de
// locales (o en el nivel superior). root no: otros hilos lo cambian.
static inline KValue var_first_scope(VM* vm) {
    return kv_is_null(vm->context) ? vm->globals : vm->context;
}

// Época de un diccionario sin llamar a DataCore: el campo epoch de su
// DcTable o DcTree (estructuras públicas de structure.h). NULL si no es uno
// de los dos (SharedMap: sus celdas no se prestan).
VM_HOT const uint32_t* dict_epoch_at(KValue d) {
    if (!kv_is_handle(d)) return NULL;
    void* obj = arena_get_unchecked(d);
    if (!obj) return NULL;
    switch (kv_handle_type(d)) {
        case TYPE_HASH_TABLE: return &((DcTable*)obj)->epoch;
        case TYPE_AVL_TREE:   return &((DcTree*)obj)->epoch;
        default:              return NULL;
    }
}

// Celda de la variable c (índice + 1), si el ámbito sigue siendo el mismo
// diccionario y nadie añadió ni quitó claves. Comparar el handle (con su
// generación) asegura que el objeto es el mismo y está vivo: entonces su
// campo epoch sigue en el mismo sitio.
VM_HOT KValue* var_cell_at(VM* vm, uint32_t c) {
    BcVarCell* vc = &vm->bytecode->cells[c - 1];
    if (!kv__identical(vc->dict, var_first_scope(vm)) || *vc->epoch_at != vc->epoch) return NULL;
    return vc->cell;
}

// La celda del campo, si `dict` es el objeto de la última vez y no cambió de
// forma. dict está vivo (lo tiene quien llama), así que si es el mismo
// handle, su epoch se puede leer.
VM_HOT KValue* fast_field_get(VM* vm, const BcFast* fs, KValue dict) {
    BcVarCell* fc = &vm->bytecode->cells[fs->field - 1];
    if (!kv__identical(fc->dict, dict) || *fc->epoch_at != fc->epoch) return NULL;
    return fc->cell;
}

static inline KValue* var_cell_get(VM* vm, size_t at) {
    BcStruct* bc = vm->bytecode;
    if (at >= bc->operands_size) return NULL;
    uint32_t c = bc->operands[at].cell;
    if (!c) return NULL;
    BcVarCell* vc = &bc->cells[c - 1];
    KValue scope = var_first_scope(vm);
    if (!kv__identical(vc->dict, scope) || *vc->epoch_at != vc->epoch) return NULL;
    return vc->cell;
}

// Tabla de locales por nombre del marco actual: en las funciones con
// posiciones no existe hasta que una asignación a un nombre nuevo la pide.
static inline KValue vm_scope(VM* vm) {
    if (kv_is_null(vm->context)) vm->context = dc_table_new(8);
    return vm->context;
}

// El campo de x.k (su clave, en fs->value) con otro objeto que la última vez,
// p. ej. uno nuevo en cada vuelta. NULL si no está. Fuera de línea: con él
// dentro, load_var_fast hacía más lentos los programas que no lo usan.
KValue* vm_field_miss(VM* vm, BcFast* fs, KValue value) __attribute__((noinline));

// LOAD_VAR ya decodificado: la variable (y el campo, con x.k) por su celda.
// false si hay que ir por el camino largo. Lo usan el executor y el JIT.
VM_HOT bool load_var_fast(VM* vm, BcFast* fs) {
    KValue* known = fs && fs->cell ? var_cell_at(vm, fs->cell) : NULL;
    if (!known) return false;
    KValue value = *known;
    KValue* field = fs->field ? fast_field_get(vm, fs, value) : NULL;
    if (__builtin_expect(fs->field && !field, 0)) field = vm_field_miss(vm, fs, value);
    if (fs->field && !field) return false;   // por el camino largo
    if (field) value = *field;
    dc_retain(value);
    vm->pc = fs->end;
    vm_stack_push(vm, value);
    return true;
}

// STORE_VAR ya decodificado, por la celda de la variable.
VM_HOT bool store_var_fast(VM* vm, BcFast* fs) {
    KValue* known = fs && fs->cell ? var_cell_at(vm, fs->cell) : NULL;
    if (!known) return false;
    KValue value = vm_stack_pop(vm);
    KValue old = *known;
    *known = value;   // la referencia del stack pasa a la variable
    dc_release(old);
    KValue g = kv_is_null(vm->globals) ? vm->context : vm->globals;
    if (kv__identical(var_first_scope(vm), g)) vm->state_version++;
    vm->pc = fs->end;
    return true;
}

// ---------------------------------------------------------------- operandos

// La distancia de un salto, en pc; deja pc tras ella.
VM_HOT bool read_jump(VM* vm, const DcBuffer* buf, bc_jump_t* offset) {
    if (__builtin_expect(vm->pc + BC_JUMP_SIZE > buf->head, 0)) return false;
    memcpy(offset, buf->buffer + vm->pc, BC_JUMP_SIZE);
    vm->pc += BC_JUMP_SIZE;
    return true;
}

// Como vm_read_operand_cached, pero el valor queda prestado de la caché (sin
// retain ni release en cada ejecución: cada uno valida el handle). *owned es
// true solo si no cupo en la caché y hay que soltarlo.
static inline bool read_operand_ref(VM* vm, DcBuffer* buf, int8_t tipo, KValue* out, bool* owned) {
    BcStruct* bc = vm->bytecode;
    size_t at = buf->tail;
    if (at < bc->operands_size) {
        BcOperand* slot = &bc->operands[at];
        if (slot->end) {
            *out = slot->value;
            buf->tail = slot->end;
            *owned = false;
            return true;
        }
    }
    if (!vm_read_operand_cached(vm, buf, tipo, out, false)) return false;
    // Si quedó en la caché, ella tiene su propia referencia: se suelta la nuestra.
    if (at < bc->operands_size && bc->operands[at].end) {
        dc_release(*out);
        *owned = false;
    } else {
        *owned = true;
    }
    return true;
}

// ---------------------------------------------------------------- llamadas

// o.nombre(args). true: era un método de la VM y *result es lo que da. false:
// hay que llamar a *func, el campo del objeto (null, y el error ya dicho, si
// no existe). Suelta `self`; los argumentos siguen siendo de quien llama.
VM_HOT bool call_method(VM* vm, KValue self, KValue name, const KValue* args, size_t argc,
                        KValue* result, KValue* func) {
    const char* method = dc_string_chars(name);
    if (!dc_is_dict(self) && vm_builtin_method(vm, self, method, args, argc, result)) {
        dc_release(self);
        return true;
    }
    KValue field = vm_path_step(self, name);
    // o.keys() y o.values(), si el objeto no tiene un campo que se llame así.
    if (kv_is_null(field) && dc_is_dict(self) && vm_builtin_method(vm, self, method, args, argc, result)) {
        dc_release(self);
        return true;
    }
    if (kv_is_null(field) && !dc_is_dict(self)) {
        vm_no_method(vm, self, method);
    }
    dc_retain(field);
    dc_release(self);
    *func = field;
    return false;
}

#endif // KINTSUGI_EXECUTOR_INTERNAL_H
