#ifndef COMPILER_H
#define COMPILER_H

// Lo que comparten la gramática (parsers/piece.y, markup.yinc) y los archivos de
// esta carpeta, que emiten el bytecode. Solo para el compilador: lo que usa quien
// compila un programa está en Parser.h.

#include "DataCore.h"
#include "TokenClassifier.h"
#include "bytecode.h"
#include "VMInstruction.h"

#define PIECE_MAX_FUNCTIONS 64

// name: KV_NULL si no tiene. Para depurar (solo en memoria): dname, su
// nombre aunque no lo lleve en el bytecode, y locals, el de cada local.
typedef struct { KValue body; uint8_t params; KValue name; KValue dname; KValue locals; } PieceFn;
typedef struct { KValue buffer_obj; DcBuffer* buffer; KValue constants; bool has_constants; uint32_t block; } PieceSaved;

#define PIECE_MAX_LOOPS 64
#define PIECE_NO_JUMP ((size_t)-1)
typedef struct {
    size_t continue_target;   // adónde salta continue
    size_t exit_patch;        // salto de salida a parchear (JZ / FOR), o PIECE_NO_JUMP
    size_t body_patch;        // for de C: JMP de la condición al cuerpo
    size_t cond_start;        // for de C: inicio de la condición
    size_t step_start;        // for de C: inicio del paso
    size_t* breaks;
    size_t break_count, break_capacity;
    uint32_t tries;           // try abiertos al empezar: break y continue cierran los de dentro
    int function_depth;
    struct PieceSwitch* choice;   // si no es un bucle sino un switch
} PieceLoop;

// switch (v) { case a: case b: ... default: ... }
//   v en una variable escondida; por cada grupo de etiquetas:
//   v != a; JZ cuerpo; v != b; JZ cuerpo; JMP siguiente; cuerpo: ...; JMP fin
// y al final, si ninguno valió, JMP al cuerpo de default. Un cuerpo no
// sigue en el siguiente case: acaba solo (el break sobra, pero vale).
typedef struct PieceSwitch {
    char value[24];           // la variable escondida
    size_t next;              // JMP al grupo siguiente por parchear, o PIECE_NO_JUMP
    size_t fallback;          // dónde empieza el cuerpo de default, o PIECE_NO_JUMP
    bool labels_default;      // default está en el grupo de etiquetas abierto
    bool has_default;
    size_t* matches;          // JZ al cuerpo del grupo abierto
    size_t match_count, match_capacity;
} PieceSwitch;

// Un valor que hace falta dos veces va a una variable escondida.
typedef struct { char name[24]; } Temporary;

// Los argumentos de una llamada: cuántos y cuáles llevan ... delante.
typedef struct {
    uint32_t count;
    bool     spreads;
    uint8_t  map[VM_SPREAD_BYTES(255)];
} PieceArgs;

typedef struct { const char* name; const char* best; int distance; } PieceGuess;

// ==================== ESTADO ====================

/** Una función abierta: la [0] es la de más fuera. Sus nombres, en locals.c. */
typedef struct {
    KValue     locals;        // nombre -> índice
    uint32_t   local_count;
    size_t     enter_pos;     // dónde parchear OP_ENTER n
    KValue     tree;          // la función (prestada; functions.c)
    KValue     captures;      // nombres que toma de las de fuera, en orden
    KValue     boxed;         // nombres en caja -> true
    PieceSaved outside;       // el búfer del código de fuera
} OpenFunction;

/**
 * Todo lo que recuerda el compilador de piece.y mientras compila. El único que
 * hay es de compiler.c (parserManage): los demás lo reciben. Se compila un
 * programa cada vez, en un solo hilo.
 */
// Los que no quepan se quedan con su JZ_KEEP o JNZ_KEEP: funciona igual.
#define PIECE_RECENT_LOGIC 32

/** Una posición del código (`at` = 0: ninguna). */
typedef struct {
    uint32_t block;
    size_t   at;
} CodeMark;

typedef struct Compiler {
    BcStruct* bc;             // el bytecode que se escribe; tras compilar, el resultado
    bool failed;              // hubo un error: parserManage no devuelve bytecode

    // Lo fija quien compila (Parser.h) y sigue igual en la compilación siguiente.
    bool     all_named;       // todas las funciones llevan su nombre (la shell)
    uint32_t function_base;   // funciones que ya tiene la VM (la shell añade más)
    bool   (*known)(const char* name);   // ¿existe fuera del programa? NULL: no se avisa

    // prescan.c: lo que se sabe de los tokens antes de compilar
    KValue fn_index;          // nombre -> índice (las funciones que van sin nombre)
    KValue fn_named;          // nombre -> true (las que llevan nombre)
    KValue exports;           // nombres de !# export, en orden
    KValue shared;            // función k -> {variable que cambia una de dentro: true}

    // functions.c y locals.c
    int          depth;       // funciones abiertas
    OpenFunction open[PIECE_MAX_FUNCTIONS];
    PieceFn*     fns;         // las compiladas, por su índice
    uint32_t     fn_next, fn_cap;

    // names.c
    KValue uses;              // global que se lee -> token del primer uso
    KValue defs;              // global que se crea -> true
    KValue consts[PIECE_MAX_FUNCTIONS + 1];   // [0]: globales; [d]: función d. nombre -> ¿es const?
    KValue global_sets;       // global que se asigna -> token de la primera vez

    // loops.c
    PieceLoop loops[PIECE_MAX_LOOPS];
    int       loop_count;
    uint32_t  tries;          // try abiertos donde se compila (sin contar catch)
    // Los últimos a && b y a || b: el campo de su salto y dónde acaban (logicEnd).
    struct { uint32_t block; size_t at, end; } logic[PIECE_RECENT_LOGIC];
    unsigned  logic_count;
    CodeMark  after_not;      // tras el último NOT
    CodeMark  after_return;   // tras el último RETURN

    // values.c
    unsigned temporaries;     // variables escondidas ($t0, $t1...)
    size_t   get_index_end;   // posición tras el último GET_INDEX
    // El último a[i] como valor: dónde está su GET_INDEX y dónde acaba el
    // valor (más allá en a?.[i], que sigue con la rama del null).
    struct { uint32_t block; size_t at, end; } last_index;

    // markup.c
    KValue markup_orders;     // un arreglo desde el primer elemento
} Compiler;

// ==================== compiler.c ====================

/** Un error donde va el compilador (token_report_here): no habrá bytecode. */
void piece_error(Compiler* c, const char* message);
/** var NAME = value; en el nivel superior: lo que crean !# charget y !# define. */
void compiler_define_global(Compiler* c, const char* name, KValue value);
// ==================== prescan.c ====================

void piece_prescan(Compiler* c, KValue tokens);
void prescan_reset(Compiler* c);

// ==================== props.c ====================

void check_props(KValue tokens, uint32_t n);

// ==================== names.c ====================

void noteDef(Compiler* c, const char* name);
void noteUse(Compiler* c, const char* name);
const char* shownName(const char* name);
void noteConst(Compiler* c, const char* name, bool constant);
bool isCaptured(Compiler* c, int depth, const char* name);
void checkAssign(Compiler* c, const char* name);
bool piece_guess_visit(const char* key, KValue value, void* ud);
void piece_check_names(Compiler* c);
void names_reset(Compiler* c);

// ==================== locals.c ====================

bool inFunction(Compiler* c);
int localIndex(Compiler* c, const char* name);
int declareLocal(Compiler* c, const char* name);
void emitLocalOp(Compiler* c, uint8_t op, int idx);
bool isBoxed(Compiler* c, int depth, const char* name);
void noteBoxed(Compiler* c, int depth, const char* name);
void emitNewBox(Compiler* c, int idx);
#define PIECE_CALLEE (-2)   // el nombre de la propia función anidada
int resolveName(Compiler* c, const char* name);
void storeName(Compiler* c, const char* name);
void declareName(Compiler* c, const char* name);
/** var, let o const (name: su token), con su valor en la pila. */
void declareVar(Compiler* c, KValue name, bool constant);
/** var x; */
void declareEmpty(Compiler* c, const char* name);
size_t emitForName(Compiler* c, const char* name);

// ==================== functions.c ====================

int functionIndex(Compiler* c, const char* name);
KValue functionTree(const char* kind);
KValue functionNamed(Compiler* c, KValue name);
/** Un parámetro {name, key: value} (name: su token; key NULL: solo el nombre). */
KValue paramTree(KValue name, const char* key, KValue value);
/** Empieza el cuerpo. Se queda con params (un arreglo, o KV_NULL); devuelve fn. */
KValue beginFunction(Compiler* c, KValue fn, KValue params);
void endFunction(Compiler* c, KValue fn);
void functions_reset(Compiler* c);

// ==================== values.c ====================

Temporary emitStoreTemporary(Compiler* c);
void emitLoadName(Compiler* c, const char* name);
void emitLoadPath(Compiler* c, KValue path);
/** list con item al final; KV_NULL: un arreglo nuevo. No se queda con item. */
KValue listWith(KValue list, KValue item);
/** "a.b" -> ["a", "b"] */
KValue dottedPath(const char* name);
void emitPushText(Compiler* c, const char* text);
/** path.name (dot y name: sus tokens). */
KValue memberOf(Compiler* c, KValue path, KValue dot, KValue name);
/** [x][i] -> [x[i]] */
void emitIndex(Compiler* c);
void emitOptionalIndex(Compiler* c, size_t skip);
/** x++ (OP_ADD) y x-- (OP_SUB) */
void emitStep(Compiler* c, KValue path, uint8_t op);
/** [a][b] -> [a ** b] */
/** [k][o] -> [k in o] */
void emitHasKey(Compiler* c);
void indexOrNull(Compiler* c);
KValue prepareAssign(Compiler* c, KValue path);
void finishAssign(Compiler* c, KValue target);
KValue compoundPrepare(Compiler* c, KValue path, uint8_t op);
void compoundFinish(Compiler* c, KValue pair);
size_t arrayFlush(Compiler* c, size_t state);
size_t arrayElement(Compiler* c, size_t state);
void arrayFinish(Compiler* c, size_t state);
void emitArraySpread(Compiler* c);
void emitMergeFields(Compiler* c);
void emitObjectLiteral(Compiler* c, size_t state);
size_t objectSpreadOpen(Compiler* c, size_t state);

// ==================== calls.c ====================

void argumentAdd(Compiler* c, PieceArgs* args, bool spread);
void emitHiddenMethod(Compiler* c, const char* name, uint8_t argc);
size_t emitUnlessNull(Compiler* c);
void emitNullResult(Compiler* c, size_t skip);
KValue callStart(Compiler* c, KValue B);
KValue callUnlessNull(Compiler* c, KValue call);
KValue optionalCallStart(Compiler* c, KValue path, KValue dot);
void emitCallTo(Compiler* c, KValue call, const PieceArgs* args);

// ==================== loops.c ====================

/** Un salto hacia delante: devuelve dónde parchearlo (patchJump). */
size_t emitForwardJump(Compiler* c, uint8_t op);
/** Fin de a && b o a || b: `skip` es el campo de su salto. */
void logicEnd(Compiler* c, size_t skip);
void emitNot(Compiler* c);
/** return, con el valor en la pila. */
void emitReturnValue(Compiler* c);
/** ¿Lo último escrito acaba en `mark` y ningún salto llega aquí? */
bool endsWith(Compiler* c, CodeMark mark);
/** Fin de una rama: salta al final (se devuelve) y `skip` llega aquí, a la otra. */
size_t emitElse(Compiler* c, size_t skip);
PieceLoop* loopBegin(Compiler* c, size_t continue_target, size_t exit_patch);
bool inLoop(Compiler* c);
PieceLoop* loopTop(Compiler* c);
void emitJumpBack(Compiler* c, size_t target);
void emitBreak(Compiler* c);
void emitContinue(Compiler* c);
void loopEnd(Compiler* c);
/** Fin del cuerpo: otra vuelta, y aquí la salida. */
void loopRepeat(Compiler* c);
void switchBegin(Compiler* c);
void switchCase(Compiler* c);
void switchCaseEnd(Compiler* c);
void switchDefault(Compiler* c);
void switchBody(Compiler* c);
void switchEnd(Compiler* c);
void forIn(Compiler* c, const char* name);
void forPair(Compiler* c, KValue key, KValue value);
void forCondition(Compiler* c, size_t start, bool condition);
void forStepEnd(Compiler* c);
size_t tryBegin(Compiler* c);
size_t tryEnd(Compiler* c, size_t start);
void loops_reset(Compiler* c);

// ==================== link.c ====================

bool piece_link(Compiler* c);

// ==================== markup.c ====================

void markupOpen(Compiler* c, KValue token);
/** true si es class. */
bool markupAttrName(Compiler* c, KValue name);
void markupSpread(Compiler* c);
void emitBindPath(Compiler* c, const char* name);
void markup_order_add(Compiler* c, char kind, const char* text);
void markup_order_class(Compiler* c);
void markup_element_call(Compiler* c);
void markup_reset(Compiler* c);

// ==================== syntax.c ====================

void syntaxError(Compiler* c, int kind, KValue token);

#endif
