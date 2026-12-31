#ifndef VM_INSTRUCTIONS_H
#define VM_INSTRUCTIONS_H
#include <pthread.h>
#include "DataCore.h"
#include "vm_log.h"   // LOG_ERROR y LOG_WARN con el sitio del programa
#include "kintsugi_calls.h"   // lo que también usan los plugins: vm_call, variables globales...

// Forward declaration de BcStruct
// La definición completa está en bytecode.h
// Los archivos .c que usen campos de BcStruct deben incluir bytecode.h
#ifndef BCSTRUCT_TYPEDEF
#define BCSTRUCT_TYPEDEF
typedef struct BcStruct BcStruct;
#endif

// ============================================================================
// LA VM: máquina de pila
// ============================================================================

// Configuración de la VM
#define VM_STACK_INITIAL 256     // Capacidad inicial del stack
#define VM_STACK_MAX 65536       // Capacidad máxima del stack (64KB)
#define VM_CALL_STACK_MAX 5000   // Máximo de llamadas anidadas (la pila crece según hace falta)
#define VM_NESTED_MAX 256        // Máximo de vm_call dentro de otra (map de un map...): gastan pila de C

/**
 * @brief Frame de llamada para call stack
 */
typedef struct {
    size_t return_pc;            // PC donde retornar
    size_t frame_start;          // Inicio del frame en el stack
    KValue saved_context;        // Contexto (ámbito) del que llama; se restaura al volver
    size_t locals_base;          // Sus locales por posición: vm->locals[base .. base+n)
    uint16_t nlocals;
    KValue callee;               // La función que se ejecuta (con su referencia): OP_LOAD_CALLEE
} CallFrame;

// Un try abierto (OP_TRY): adónde ir si hay un error y cómo estaba la VM.
typedef struct {
    size_t depth;                // call_depth de la función que lo abrió
    size_t sp;
    size_t catch_pc;
} VmTry;

/**
 * @brief Resultado de ejecutar un paso de la VM
 */
typedef enum {
    VM_STEP_RUNNING = 0,  // VM ejecutando normalmente
    VM_STEP_WAITING = 1,  // VM esperando por evento externo
    VM_STEP_HALTED  = 2   // VM detenida (HALT o error)
} VmStepResult;



/**
 * Variables globales de la VM (fase 14: KValue).
 * root es un árbol del heap principal. Todo lo que se guarda en root se marca
 * inmortal (vm_root_put): así varios workers pueden leerlo a la vez sin tocar
 * contadores locales.
 */
extern KValue root;
/** Inserta en root con el candado de escritura y marca el valor inmortal. */
void vm_root_put(const char* name, KValue value);
/**
 * Candado de root. Lectura: LOAD_VAR. Escritura: createVm,
 * plugin_autoload y cualquier otro cambio en root.
 */
extern pthread_rwlock_t root_lock;
/** Sube con cada cambio en root (con el candado de escritura): lo que se leyó
 *  de root con la misma versión sigue valiendo (caché de LOAD_VAR). */
extern _Atomic uint32_t root_version;
extern pthread_t threads[2];
extern pthread_t watcher_thread;


// Tipos de la VM: rango 64–95. Antes eran
// 8 y 9 y chocaban con TYPE_ARRAY y TYPE_AVL_TREE.
enum {
    TYPE_VM = 64,  // VM estándar
    TYPE_VMD= 65,  // VM con daemon (mismo pool que TYPE_VM)
    TYPE_WAITER = 66,        // Waiter (arena, rango VM 64–95)
    TYPE_TIME_WATCHER = 67,  // TimeWatcher
};

typedef struct VM VM;

// Lo que mira un depurador (ctl/src/debugger.c) mientras se ejecuta la VM. Con uno, las instrucciones
// van de una en una y sin JIT (engine/executor.c); sin él no cuesta nada. No se copia: es de quien lo puso.
typedef struct VmDebug {
    const uint8_t* marks;        // qué hay en cada pc (los bits son del depurador)
    size_t size;
    uint8_t watch;               // con un bit de estos en marks[pc] se llama a place; VM_DEBUG_ANY, siempre
    void (*place)(VM* vm, struct VmDebug* d);                    // antes de la instrucción de vm->pc
    void (*turn)(VM* vm, struct VmDebug* d);                     // de vez en cuando, y al empezar cada llamada
    void (*error)(VM* vm, struct VmDebug* d, size_t pc, const char* message);   // un error sin catch, ya dicho
} VmDebug;
#define VM_DEBUG_ANY 0x80

/**
 * @brief Estructura principal de la máquina virtual
 */
struct VM {
    uint8_t type;                         // TYPE_VM o TYPE_VMD
    char* file;                           // Ruta del archivo de bytecode cargado
    KValue context;                       // Ámbito actual: globals o las locales de la función
    KValue globals;                       // Variables globales del programa (tabla)
    uint64_t state_version;               // Sube cada vez que cambia una variable global
    
    // PILA
    KValue* stack;                        // Stack de ejecución (cada slot con su referencia)
    size_t sp;                            // Stack pointer (apunta al siguiente slot libre)
    size_t stack_capacity;                // Capacidad actual del stack
    
    // CALL STACK (para funciones definidas por usuario)
    CallFrame* call_stack;                // Stack de llamadas (crece hasta VM_CALL_STACK_MAX)
    size_t call_cap;
    size_t call_depth;                    // Profundidad actual de llamadas
    size_t nested;                        // vm_call dentro de otra ahora mismo (VM_NESTED_MAX)
    // try / catch (engine/errors.c). Un error dentro de un try queda en
    // `error` (has_error) con running = false hasta que vm_execute_run lo
    // lleva a su catch. Los try por debajo de try_base no cuentan: son de
    // fuera de la función que llamó un plugin (in_plugin: se ejecuta uno).
    VmTry* tries;
    size_t try_count, try_cap, try_base;
    KValue error;
    bool   has_error;
    bool   uncaught;                      // un throw sin catch: acaba lo que se ejecuta
    bool   in_plugin;
    // LOCALES POR POSICIÓN (OP_ENTER / LOAD_LOCAL / STORE_LOCAL), con su referencia
    KValue* locals;
    size_t locals_top;
    size_t locals_cap;
    // FUNCIONES DEL PROGRAMA (OP_FUNCTIONS / OP_LOAD_FN), con su referencia
    KValue* functions;
    uint32_t function_count;
    uint32_t function_cap;
    
    size_t pc;                            // Program counter (offset en bytecode)
    BcStruct* bytecode;                   // Bytecode cargado (.kbc)
    bool running;                         // Estado de ejecución perf record /
    _Atomic int pending_waiters;          // Waiters activos (la VM suma, el hilo de waiters resta)
    char wait_reason[64];                 // Razón de espera
    // `await` (OP_AWAIT): con can_suspend (vm_step, el scheduler), una VM
    // que espera un waiter pendiente se suspende: awaiting = 1 hasta que el
    // servicio de esperas lo termine (y lo pone a 0). awaited es ese waiter
    // (con su referencia; solo lo toca la VM). Sin can_suspend (vm_run, una
    // llamada anidada) se espera bloqueando el hilo, sin gastar CPU.
    _Atomic int awaiting;
    KValue awaited;
    bool can_suspend;
    // Una función nativa devolvió un waiter con auto_await y la VM se
    // suspendió tras la llamada: al seguir, el waiter de la cima de la pila se
    // cambia por su resultado (vm_execute_run).
    bool await_call;
    // vm_call_task: la llamada anidada con esta base (call_depth al entrar)
    // puede pararse en un await pendiente; el executor pone task_yield y
    // vuelve. VM_NO_DEPTH si no hay ninguna.
    size_t task_base;
    bool task_yield;
    _Atomic bool end_waiting;             // terminó y espera sus waiters (vm_step)
    // exit(code) (kvm_exit): la VM se para y no vuelve a arrancar, tampoco
    // desde una llamada anidada (vm_call); quien la ejecuta sale con exit_code.
    bool exit_requested;
    int exit_code;
    // Hubo un error de ejecución (el programa sigue): kintsugictl y kintsugiVm
    // terminan con 1 si el script no pidió otro código con exit().
    bool failed;
    // Parar desde fuera (el demonio): las llamadas anidadas (un map, un
    // onClick) lo miran entre tandas de instrucciones. deadline_ms: hora
    // (CLOCK_MONOTONIC) en la que se corta, o 0. Ver vm_must_stop.
    _Atomic bool stop_requested;
    long long deadline_ms;
    VmDebug* debug;                       // NULL: nadie la depura
};

/** ¿Hay que cortar lo que ejecuta? (se pidió parar o pasó su plazo) */
bool vm_must_stop(const VM* vm);

// ============================================================================
// JUEGO DE INSTRUCCIONES (un byte cada opcode, y detrás sus operandos)
// ============================================================================

enum {
    // --- Grupo 0x00-0x03: Stack Operations ---
    OP_PUSH_NULL = 0x00,    // Push NULL al stack
    OP_PUSH_OBJ  = 0x01,    // Push objeto: [OP][TIPO][OBJETO]
    OP_POP       = 0x03,    // Pop y descartar valor del stack
    OP_DUP2      = 0x04,    // Duplica los dos de la cima: [a][b] -> [a][b][a][b] (a[i] += v)
    
    // --- Grupo 0x10-0x17: Aritmética (Stack-based) ---
    OP_ADD       = 0x10,    // Pop b, Pop a, Push (a + b)
    OP_SUB       = 0x11,    // Pop b, Pop a, Push (a - b)
    OP_MUL       = 0x12,    // Pop b, Pop a, Push (a * b)
    OP_DIV       = 0x13,    // Pop b, Pop a, Push (a / b)
    OP_MOD       = 0x14,    // Pop b, Pop a, Push (a % b)
    OP_POW       = 0x1D,    // Pop b, Pop a, Push (a ** b), como math.pow
    OP_NEG       = 0x15,    // Pop a, Push (-a) - Negación unaria
    OP_NOT       = 0x16,    // Pop a, Push (!a) - NOT lógico
    
    // --- Grupo 0x17-0x1A: Comparaciones ---
    OP_EQ        = 0x17,    // Pop b, Pop a, Push (a == b)
    OP_NEQ       = 0x18,    // Pop b, Pop a, Push (a != b)
    OP_LT        = 0x19,    // Pop b, Pop a, Push (a < b)
    OP_GT        = 0x1A,    // Pop b, Pop a, Push (a > b)
    OP_LTE       = 0x1B,    // Pop b, Pop a, Push (a <= b)
    OP_GTE       = 0x1C,    // Pop b, Pop a, Push (a >= b)
    
    // --- Grupo 0x30-0x33: Variables y Arrays ---
    OP_LOAD_VAR  = 0x30,    // Cargar ruta: [OP][TIPO][RUTA] -> Push valor. Ruta [true, ...]: parte de la cima del stack
    OP_STORE_VAR = 0x31,    // Guardar variable: [OP][TIPO][KEY] -> context[key] = Pop
    OP_MAKE_ARRAY = 0x32,   // Crear array: [OP][COUNT] -> Pop COUNT elementos, Push array
    OP_GET_INDEX = 0x33,    // Acceso por índice: [OP] -> Pop index, Pop array, Push array[index] (u objeto[clave])
    OP_GET_INDEX_OR_NULL = 0x3A,   // Como OP_GET_INDEX, pero null si el índice está fuera del arreglo:
                            // a[i] justo antes de ?? o ?.
    OP_DECL_VAR  = 0x34,    // Declarar (var/let/const): [OP][TIPO][KEY] -> ámbito actual[key] = Pop
    // --- Grupo 0x35-0x37: Objetos ---
    OP_MAKE_OBJECT = 0x35,  // Crear objeto: [OP][COUNT] -> Pop COUNT pares (clave, valor), Push objeto
    OP_SET_ITEM  = 0x36,    // a[i] = v / o.k = v: [OP] -> Pop valor, Pop clave, Pop contenedor; lo cambia en su sitio
    // --- Locales por posición (dentro de funciones con OP_ENTER) ---
    OP_LOAD_LOCAL  = 0x37,  // [OP][IDX_u16] -> Push local[IDX]
    OP_STORE_LOCAL = 0x38,  // [OP][IDX_u16] -> local[IDX] = Pop (var, asignación y parámetros)
    OP_FOR_LOCAL   = 0x39,  // Como OP_FOR, con la variable en local[IDX]: [OP][IDX_u16][EXIT_i32]

    // --- Grupo 0x40-0x44: Control de flujo ---
    OP_FOR       = 0x40,    // Paso de for-in: [OP][TIPO][NOMBRE][EXIT_i16]. Stack: [array][índice];
                            // si quedan elementos declara NOMBRE = array[índice] e incrementa el
                            // índice, si no salta EXIT (sin sacar nada: la salida hace POP POP)
    OP_JMP       = 0x41,    // Salto incondicional: [OP][OFFSET_i16]
    OP_JZ        = 0x42,    // Salto si cero: [OP][OFFSET_i16] -> Pop, saltar si 0/false
    OP_JNZ       = 0x56,    // Salto si verdadero: [OP][OFFSET] -> Pop, saltar si no es falso
    OP_JZ_KEEP   = 0x43,    // a && b: [OP][OFFSET] -> si la cima es falsa salta y la deja
                            // (es el resultado); si no, la saca y sigue con b
    OP_RETURN    = 0x44,    // Retornar de función: [OP] -> Pop retval, retornar, Push retval
    OP_CALL      = 0x45,    // Llamar: [OP][ARGC] -> Pop ARGC args, Pop función, Push resultado
    OP_FUNCTIONS = 0x48,    // Tabla de funciones (primera instrucción): [OP][N_u16] y N veces
                            // [REL_i32][PARAMS_u8][FLAGS_u8][NOMBRE si FLAGS&1]; el cuerpo está en
                            // (fin de la tabla + REL). Crea las funciones en vm->functions y pone
                            // las que tienen nombre (exportadas) en las globales.
    OP_LOAD_FN   = 0x49,    // [OP][IDX_u16] -> Push vm->functions[IDX] (funciones sin nombre)
    OP_ENTER     = 0x47,    // Primera instrucción del cuerpo: [OP][N_u16] locales por posición
                            // (vm_enter_user_function la lee y la salta; si se ejecuta, no hace nada)
    OP_ITER      = 0x46,    // Iterable a array: [OP] -> Pop valor, Push array (arreglo: el mismo;
                            // objeto: sus claves; texto: sus caracteres; número n: 0..n-1)
    OP_CLOSURE   = 0x4B,    // Función con variables capturadas: [OP][IDX_u16][N_u8][SLOT_u16 x N]
                            // -> Pop N valores, Push {__call: functions[IDX], __env: [slot, valor...]}.
                            // Al entrar, cada valor va a la local SLOT (captura por valor).
    OP_LOAD_CALLEE = 0x4C,  // [OP] -> Push la función que se está ejecutando (recursión de una
                            // función anidada, que es un closure)
    OP_CALL_METHOD = 0x4D,  // [OP][TIPO][NOMBRE][ARGC] -> Pop ARGC args, Pop objeto. Arreglo,
                            // texto o número: su método (map, filter, join...); si no, llama al
                            // campo NOMBRE del objeto, como OP_CALL.
    OP_JNZ_KEEP  = 0x4F,    // a || b: [OP][OFFSET] -> si la cima es verdadera salta y la
                            // deja; si no, la saca y sigue con b
    OP_AWAIT     = 0x4E,    // `await x`: [OP] -> Pop x; si es un waiter, Push su resultado cuando
                            // termine (null si se canceló); si no, Push x. Pendiente: la VM se
                            // suspende (vm_step) o espera bloqueada (vm_run, llamada anidada).
    OP_CALL_SPREAD = 0x50,  // f(a, ...b): [OP][N][MAPA] -> como OP_CALL con N valores; los que
                            // marca el mapa de bits (VM_SPREAD_BYTES(N) bytes) son arreglos (ya
                            // pasados por OP_ITER) y cada elemento es un argumento
    OP_CALL_METHOD_SPREAD = 0x51,  // o.f(a, ...b): [OP][TIPO][NOMBRE][N][MAPA], como OP_CALL_METHOD
    // --- Errores y parámetro ...resto ---
    OP_TRY       = 0x52,    // try { ... }: [OP][OFFSET_i32] -> si hay un error hasta su END_TRY, la
                            // pila vuelve a como está aquí, Push error y salta a OFFSET
    OP_END_TRY   = 0x53,    // [OP] -> cierra el último TRY
    OP_THROW     = 0x54,    // throw x: [OP] -> Pop x; va al catch (sin ninguno, acaba el programa)
    OP_REST      = 0x55,    // function f(a, ...b), tras ENTER: el último parámetro recibe un arreglo
                            // con los argumentos que queden (lo hace vm_enter_user_function)
};
// Bytes del mapa de OP_CALL_SPREAD: un bit por valor.
#define VM_SPREAD_BYTES(n) (((size_t)(n) + 7) / 8)


/** Aritmética con inmediatos (int op double -> double; int / int trunca). */
KValue vm_math(KValue a, KValue b, int op);
/** Verdad de un valor para JZ y NOT. */
bool   vm_truthy(KValue v);


VM* createVm(const char* name, const char* file, bool dir);
/** VM sin programa ni sitio en root (la de un worker de parallel): quien la
 *  crea le pone vm->bytecode; vm_destroy lo libera. */
VM* vm_create_detached(const char* name);
/** Lo que llega de otro hilo (compartido y congelado) en una copia de este
 *  heap que se puede cambiar: arreglos y objetos (lo demás, el mismo valor).
 *  Referencia nueva. */
KValue vm_local_copy(KValue value);
void vm_destroy(VM* vm);
/** Enciende el recolector de ciclos (collect.h) en el heap de este hilo. Para quien
 *  ejecuta un programa en su propio hilo; el demonio no, que sus VMs comparten heap.
 *  KINTSUGI_COLLECT_EVERY=N lo fuerza cada N objetos nuevos (pruebas). */
void vm_collect_enable(void);
void vm_run(VM *vm);
/**
 * Ejecuta como mucho `quantum` instrucciones de la VM.
 * Devuelve VM_STEP_RUNNING si queda trabajo, VM_STEP_WAITING si la VM espera
 * a un waiter y VM_STEP_HALTED si terminó o falló.
 */
VmStepResult vm_step(VM* vm, size_t quantum);

/** Sin límite de profundidad en vm_execute_run. */
#define VM_NO_DEPTH ((size_t)-1)
/**
 * Ejecuta hasta `budget` instrucciones seguidas sin volver entre una y otra,
 * mientras pc < end y, si base_depth != VM_NO_DEPTH, call_depth > base_depth.
 * Devuelve vm->running (false si se paró por error o fin).
 */
bool vm_execute_run(VM* vm, size_t budget, size_t end, size_t base_depth);

/** Apila y se queda con la referencia de `value`. */
void   vm_stack_push(VM* vm, KValue value);
/** Desapila: la referencia pasa al que llama. */
KValue vm_stack_pop(VM* vm);
/** La función del programa de un closure (prestada), o KV_NULL si no es uno. */
KValue vm_closure_function(KValue value);
/** ¿Función nativa, u objeto con __call nativo? */
bool   vm_is_native(KValue function);
/** Llama a una (vm_is_native) con sus argumentos en un arreglo, los dos prestados.
 *  Referencia nueva: puede ser una espera automática, que resuelve quien llama. */
KValue vm_call_native(VM* vm, KValue function, KValue args);
/** Cambia la VM que ejecuta este hilo (para kvm_where_now) y devuelve la de antes. */
VM* kvm_current_swap(VM* vm);
/**
 * Métodos de arreglos, textos y números (a.map(f), s.split(","), n.toFixed(2)).
 * false si `self` no tiene ese método; si no, *result es una referencia nueva.
 * `args` son prestados.
 */
bool   vm_builtin_method(VM* vm, KValue self, const char* name, const KValue* args, size_t argc,
                         KValue* result);
/** Texto de un valor que no es string al concatenarlo ("n" + 3, join). */
void   vm_concat_text(KValue value, char* out, size_t size);
/** Añade a `out` cada carácter UTF-8 de `str` (for-in de un texto, split("")). */
void   vm_string_chars(KValue str, KValue out);
/** Orden de dos textos: < 0, 0 o > 0 (byte a byte: "Z" < "a", como en C). */
int    vm_string_compare(KValue a, KValue b);
/** El carácter `index` (referencia nueva), o KV_NULL si se sale. */
KValue vm_string_at(KValue str, int64_t index);
/** Caracteres UTF-8 de un texto. */
int64_t vm_string_length(KValue str);
/** Campo de un valor en una ruta (o.k, a[0], a.length, s.length): prestado o inmediato. */
KValue vm_path_step(KValue current, KValue step);
/** Suelta la tabla de funciones (al destruir la VM). */
void vm_release_functions(VM* vm);
/** Entra en una función del programa: consume `args` (referencias propias). */
bool   vm_enter_user_function(VM* vm, KValue function, KValue* args, size_t argc, size_t return_pc);
/** Igual, y se queda también con la referencia de function, salvo que devuelva false. */
bool   vm_enter_owned(VM* vm, KValue function, KValue* args, size_t argc, size_t return_pc);
/** Sale de la función actual: deja el stack del frame y restaura el ámbito. */
void   vm_leave_function(VM* vm, KValue result);
/** Un error del programa en pc: al catch de su try o, sin ninguno, a la salida
 *  con su sitio y por dónde se llegó (y la VM queda marcada: failed). */
void   vm_error(VM* vm, size_t pc, const char* format, ...) __attribute__((format(printf, 3, 4), cold));
/** ¿Hay un try que recibiría un error ahora? */
bool   vm_error_caught(const VM* vm);
/** Deja el error para su catch. false si no hay ninguno (no hace nada). */
bool   vm_error_raise(VM* vm, size_t pc, const char* message);
/** `throw value` (prestado). */
void   vm_throw(VM* vm, size_t pc, KValue value);
/** Lleva la VM al catch del error pendiente. false si no hay error o su try es
 *  de una función por debajo de base_depth. */
bool   vm_error_catch(VM* vm, size_t base_depth);
/** Un error que no se puede capturar: escribe el pendiente, si lo hay. */
void   vm_error_fatal(VM* vm);
/** Olvida los try abiertos y el error pendiente (la shell, al limpiar). */
void   vm_error_reset(VM* vm);
/** "\n      called from app.pz:3 (in f)" por cada llamada abierta, o "". */
const char* vm_error_trace(VM* vm, char* out, size_t size);
bool   vm_try_push(VM* vm, size_t catch_pc);
/** Sitio para `extra` marcos más en call_stack. false: demasiados o sin memoria. */
bool   vm_frames_reserve(VM* vm, size_t extra);
/** Contador de cambios de las variables globales (ver state_version). */
static inline uint64_t vm_state_version(const VM* vm) { return vm ? vm->state_version : 0; }
void vm_set_wait_state(VM* vm, const char* reason);
void vm_clear_wait_state(VM* vm);
/** VM a ceros en la arena (TYPE_VM) y su liberación. createVm/vm_destroy las usan. */
VM*  vm_alloc(void);
void vm_dealloc(VM* vm);
bool vm_is_waiting(const VM* vm);



#endif // VM_INSTRUCTIONS_HPP
