
#ifndef BYTECODE_H
#define BYTECODE_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include "DataCore.h"
#include "VMInstruction.h"  // Necesario para definiciones de opcodes

typedef enum { TYPE_JSON = 30, TYPE_PIECE = 31 } typeFile;

#define KINTSUGI_MAGIC 0x4B494E54  // "KINT"
// La única versión que se escribe y se lee: un .kbc de otra no se carga y hay que
// compilar su .pz otra vez. Sube con cualquier cambio de un opcode (su número,
// sus operandos o lo que hace) o del formato, también cuando se añade uno.
// Los datos guardados de los módulos del demonio no dependen de ella
// (src/demonio/modulos.c).
#define BYTECODE_VERSION 11

// Saltos: offset relativo de 32 bits tras el campo del offset.
typedef int32_t bc_jump_t;
#define BC_JUMP_SIZE ((size_t)sizeof(bc_jump_t))
// OP_ENTER y sus locales: el cuerpo de una función sigue tras él.
#define BC_ENTER_SIZE ((size_t)3)

// Operando repetido: en lugar del tipo va BC_OPERAND_REF y un varint con
// la distancia hacia atrás hasta el byte de tipo del mismo operando escrito
// antes en línea. Así cada nombre o texto se guarda una vez por programa y el
// bytecode sigue siendo relativo (la shell lo añade al final de otro sin
// cambiarlo). 0x7E no es un tipo de DataCore.
#define BC_OPERAND_REF 0x7E
#define IMPORT_PLUGIN 1

// Operando ya decodificado (caché del executor): su valor y dónde termina.
typedef struct {
    KValue   value;   // con su referencia
    uint32_t end;     // posición tras el operando; 0 = vacío
    uint32_t cell;    // LOAD_VAR/STORE_VAR: índice + 1 en BcStruct.cells (0 = ninguno)
} BcOperand;

// Instrucción ya decodificada (fase 1 del JIT), indexada por la posición de
// su opcode. Va aparte de BcOperand: un operando de longitud cero (true,
// false, null) se guarda en la posición de la instrucción siguiente.
typedef struct {
    KValue   value;   // PUSH_OBJ: la constante; SET_ITEM y LOAD_VAR x.k: la clave (con su referencia)
    uint32_t end;     // pc de la instrucción siguiente; 0 = sin decodificar
    uint32_t cell;    // LOAD_VAR/STORE_VAR: la variable, índice + 1 en cells
    uint32_t field;   // LOAD_VAR x.k y SET_ITEM o.k: el campo, índice + 1 en cells
} BcFast;

// Los campos de un MAKE_OBJECT ya ejecutado ({x: 1, y: 2} en un bucle): el
// objeto se crea con ellos ya ordenados (dc_tree_of_shape). shape.count = 0 si
// no se puede. keys: los textos de las claves, con su referencia.
typedef struct {
    DcTreeShape shape;
    KValue      keys[DC_TREE_SMALL];
} BcShape;

// Dónde está una variable: la celda del valor en un diccionario de la VM
// (dc_dict_cell). Vale mientras el diccionario sea el mismo y su época no
// cambie (nadie añadió ni quitó claves).
typedef struct {
    KValue   dict;    // prestado: solo se compara
    uint32_t epoch;
    KValue*  cell;
    // Dónde guarda el diccionario su época (campo epoch de DcTable/DcTree):
    // se compara sin llamar a DataCore. Vale mientras dict sea el mismo
    // objeto vivo (el executor lo comprueba antes de leerlo).
    const uint32_t* epoch_at;
} BcVarCell;

typedef struct {
    uint32_t block, at;                 // dónde va la distancia (en su bloque)
    uint32_t target_block, target_at;   // byte de tipo del operando de destino
} BcCrossRef;

// ----------------------------------------------------------------------------
// Información de depuración (docs/implementation/memoria-y-depurador.md).
// Solo en memoria, al ejecutar un .pz directamente: no se escribe en el .kbc,
// así que el formato del bytecode no cambia. Un .kbc no la tiene.
// ----------------------------------------------------------------------------

// Al compilar: una marca cada vez que cambia la línea (en su bloque).
typedef struct {
    uint32_t block, at;
    uint32_t line;
    uint16_t file;
} BcLineMark;

// Al compilar: el texto de lo que se llama en o.metodo(...) (block/at: el
// final de su CALL_METHOD), para que los errores digan "texto is null".
typedef struct {
    uint32_t block, at;
    char*    text;
} BcNameMark;

typedef struct {
    size_t pc;     // final de la instrucción (vm->pc al ejecutarla)
    char*  text;   // "texto", "persona.nombre"
} BcDebugName;

typedef struct {
    size_t   pc;      // desde aquí...
    uint32_t line;    // ...hasta la siguiente entrada, esta línea
    uint16_t file;    // índice en BcDebug.files
} BcDebugLine;

typedef struct {
    size_t   start, end;   // cuerpo [start, end) en el bytecode
    char*    name;         // NULL: anónima (flecha, function sin nombre)
    char**   locals;       // nombre de cada local por posición (NULL si no se sabe); "&x": su valor
                           // está en una caja, [valor], porque la cambia una función de dentro
    uint32_t nlocals;
} BcDebugFunction;

typedef struct {
    BcDebugLine*     lines;       // ordenadas por pc
    size_t           nlines;
    char**           files;
    uint16_t         nfiles;
    BcDebugFunction* functions;   // por índice de función (LOAD_FN)
    uint32_t         nfunctions;
    BcDebugName*     names;       // ordenados por pc (pueden faltar)
    size_t           nnames;
} BcDebug;

/** Línea y archivo de la instrucción en pc. false si no hay información. */
bool bcDebugWhere(const BcDebug* d, size_t pc, uint32_t* line, const char** file);
/** El texto del objeto de la llamada que termina en pc (o.metodo()), o NULL. */
const char* bcDebugNameAt(const BcDebug* d, size_t pc);
/** La función cuyo cuerpo contiene pc, o NULL (el código principal). */
const BcDebugFunction* bcDebugFunctionAt(const BcDebug* d, size_t pc);
void bcDebugFree(BcDebug* d);
/** Hash (FNV-1a) del código, para saber si un .map es de este .kbc. */
uint32_t bcDebugCodeHash(const uint8_t* code, size_t len);
/**
 * Escribe KBC_PATH.map con las líneas (src/bytecode_debug.c). Sin líneas,
 * borra el que hubiera. code/len: el código del .kbc (sin la cabecera).
 */
bool bcDebugSave(const BcDebug* d, const uint8_t* code, size_t len, const char* kbc_path);
/** Lee KBC_PATH.map si existe y es de este código; NULL si no. */
BcDebug* bcDebugLoad(const uint8_t* code, size_t len, const char* kbc_path);
/** Igual que bcDebugLoad, con el contenido del .map ya en memoria (n bytes). */
BcDebug* bcDebugLoadText(const uint8_t* code, size_t len, const char* text, size_t n);

// Distancia de una referencia entre bloques: varint de ancho fijo (con
// bytes de relleno 0x80), para poder escribirla después.
#define BC_XREF_WIDTH 4

// Estructura para mantener el proceso de serialización
struct BcStruct {
    KValue    header;      // Árbol: versión, tipo, imports (con su referencia)
    KValue    buffer_obj;  // Buffer del bytecode (con su referencia)
    DcBuffer* buffer;      // Puntero al mismo buffer para acceso directo
    const char* filename;  // Archivo destino
    // Caché de operandos indexada por su posición en el bytecode (la llena
    // el executor la primera vez que ejecuta cada instrucción).
    BcOperand* operands;
    size_t     operands_size;
    BcFast*    fast;          // por posición de opcode (fase 1 del JIT)
    size_t     fast_size;
    BcShape*   shapes;        // las de los MAKE_OBJECT (BcFast.field - 1)
    uint32_t   shapes_count, shapes_cap;
    BcVarCell* cells;
    uint32_t   cells_count, cells_cap;
    // Adónde llega el último salto parcheado (patchJump): su bloque y posición.
    uint32_t   landing_block;
    size_t     landing;
    // Un salto no cupo en 32 bits: el bytecode no vale.
    bool       jump_overflow;
    // Operandos ya escritos (bytes en hex -> posición), para las referencias.
    // Solo al compilar; has_constants dice si el árbol existe.
    KValue     constants;
    bool       has_constants;
    // Referencias entre bloques (el código principal y cada cuerpo de
    // función se compilan aparte). block: 0 = principal, k + 1 = función k.
    // Un cuerpo puede apuntar a un operando del principal o de una función
    // anterior (quedan antes en el archivo): la distancia se deja en 4 bytes
    // y piece_link la escribe al conocer las posiciones finales.
    uint32_t   block;
    KValue     shared_constants;   // clave -> [bloque, posición] (operando sin referencia)
    bool       has_shared;
    BcCrossRef* xrefs;
    size_t     xref_count, xref_cap;
    // Depuración: posición del código que se compila ahora (línea 0: no se
    // sabe), las marcas por bloque y, tras enlazar, la tabla final.
    uint32_t   dbg_line;
    uint16_t   dbg_file;
    BcLineMark* dbg_marks;
    size_t     dbg_count, dbg_cap;
    BcNameMark* dbg_names;
    size_t     dbg_ncount, dbg_ncap;
    BcDebug*   debug;   // con su memoria (freeBcStruct la libera)
    // Código máquina de los bucles (JIT, src/jit/jit.c); NULL sin JIT.
    struct BcJit* jit;
};
#ifndef BCSTRUCT_TYPEDEF
#define BCSTRUCT_TYPEDEF
typedef struct BcStruct BcStruct;
#endif

// Gestión de BcStruct
BcStruct* initStructureBc (const char* filename, typeFile type);
bool serializeBc (BcStruct *bcStruct);
BcStruct* deserializeBc (const char* filename);
/** Como deserializeBc, desde bytes ya leídos (`filename` solo para los
 *  mensajes; tiene que vivir tanto como el BcStruct). */
BcStruct* deserializeBcMemory(const void* data, size_t len, const char* filename);
/** El programa serializado (como un .kbc) en memoria nueva (malloc; *data). */
bool serializeBcMemory(const BcStruct* bc, uint8_t** data, size_t* len);
/**
 * Comprueba el código sin ejecutarlo (src/verify.c): opcodes, operandos,
 * saltos, altura de la pila, locales y funciones. false y el motivo en
 * `error` si no es un programa bien formado. deserializeBc y
 * deserializeBcMemory ya lo llaman: un .kbc que no lo pasa no se carga.
 */
bool bcVerify(BcStruct* bc, char* error, size_t error_size);
void freeBcStruct(BcStruct* bcStruct);

// Prototipo de emisión de bucle for (debe ir después de typedef BcStruct)
size_t emitFor(BcStruct* bc, const char* varname, bc_jump_t exit_offset);

// ============================================================================
// FUNCIONES DE EMISIÓN
// ============================================================================
// Funciones genéricas que reducen redundancia de código
// ============================================================================

// Emisión genérica de opcodes simples (1 byte, sin argumentos)
extern void emitOp(BcStruct* bc, uint8_t opcode);
/** Posición del código que se va a emitir (el compilador, antes de cada token). */
void bcSetPosition(BcStruct* bc, uint32_t line, uint16_t file);
/** Apunta, en la posición actual, el texto del objeto de una llamada (depuración). */
void bcNoteName(BcStruct* bc, const char* text);

// Emisión de opcode con objeto (números, strings)
extern void emitOpValue(BcStruct* bc, uint8_t opcode, KValue data);

// Emisión de opcode con nombre de variable (string)
extern void emitOpVar(BcStruct* bc, uint8_t opcode, const char* varname);

// Emisión de opcode con salto (offset)
extern void emitOpJump(BcStruct* bc, uint8_t opcode, bc_jump_t offset);

// Escribe un operando ([tipo][valor]) o, si ya se escribió igual antes,
// una referencia a él (BC_OPERAND_REF + distancia).
extern bool bcEmitOperand(BcStruct* bc, KValue value);

// Emisión de llamada: OP_CALL argc (la función está en la cima, los args debajo)
extern void emitOpArg(BcStruct* bc, int8_t argc);

// ============================================================================
// FUNCIONES DE CONVENIENCIA (Wrappers inline para compatibilidad)
// ============================================================================
// Estas son wrappers ligeros que llaman a las funciones genéricas
// El compilador las inlineará automáticamente
// ============================================================================

// Constantes
static inline void emitPushNull(BcStruct* bc) { emitOp(bc, OP_PUSH_NULL); }
static inline void emitPushValue(BcStruct* bc, KValue v) { emitOpValue(bc, OP_PUSH_OBJ, v); }

// Variables
static inline void emitStore(BcStruct* bc, const char* varname) {
    emitOpVar(bc, OP_STORE_VAR, varname);
}
static inline void emitDeclare(BcStruct* bc, const char* varname) {
    emitOpVar(bc, OP_DECL_VAR, varname);
}

// Opcode con un byte de operando ([OP][N]).
static inline void emitOpByte(BcStruct* bc, uint8_t op, uint8_t n) {
    if (!bc || !bc->buffer) return;
    dcb_write(bc->buffer, &op, sizeof op);
    dcb_write(bc->buffer, &n, sizeof n);
}
// Arrays: [a, b, ...] con `count` elementos en el stack
static inline void emitMakeArray(BcStruct* bc, uint8_t count) { emitOpByte(bc, OP_MAKE_ARRAY, count); }
static inline void emitGetIndex(BcStruct* bc) { emitOp(bc, OP_GET_INDEX); }
// Objetos: {clave: valor, ...} con `count` pares en el stack
static inline void emitMakeObject(BcStruct* bc, uint8_t count) { emitOpByte(bc, OP_MAKE_OBJECT, count); }

// Control de flujo
static inline void emitJump(BcStruct* bc, bc_jump_t offset) {
    emitOpJump(bc, OP_JMP, offset);
}
static inline void emitJumpIfZero(BcStruct* bc, bc_jump_t offset) {
    emitOpJump(bc, OP_JZ, offset);
}
static inline void emitReturn(BcStruct* bc) {
    emitOp(bc, OP_RETURN);
}

// Control
static inline void emitPop(BcStruct* bc)  { emitOp(bc, OP_POP); }

// Backpatching (para saltos condicionales)
extern size_t getCurrentOffset(BcStruct* bc);
extern void patchJump(BcStruct* bc, size_t position);
// Convierte un offset de salto a bc_jump_t; si no cabe, avisa y marca
// bc->jump_overflow (el compilador entonces no da bytecode).
extern bc_jump_t bcJumpOffset(BcStruct* bc, int64_t offset);

// Gestión de imports
bool addImport(KValue header, const char* name, uint8_t type);

#endif // BYTECODE_H