// Bucles y switch: sus saltos, break y continue.
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ------------------------------------------------------------------
// Bucles: while, for-in y for de C, con break y continue.
//
// Cada bucle abierto sabe adónde salta continue (ya emitido cuando
// empieza el cuerpo) y junta los saltos de break, que se parchean al
// cerrarlo. Un bucle recuerda la profundidad de funciones en que se
// abrió: un break dentro de una función anidada no es suyo.
// ------------------------------------------------------------------

static void loopFree(PieceLoop* loop) {
    free(loop->breaks);
    if (loop->choice) free(loop->choice->matches);
    free(loop->choice);
}

// Un error puede dejar bucles abiertos.
void loops_reset(Compiler* c) {
    for (int i = 0; i < c->loop_count; i++) loopFree(&c->loops[i]);
    c->loop_count = 0;
    c->tries = 0;
    c->logic_count = 0;
    c->after_not = c->after_return = (CodeMark){0};
}

PieceLoop* loopBegin(Compiler* c, size_t continue_target, size_t exit_patch) {
    if (c->loop_count == PIECE_MAX_LOOPS) {
        piece_error(c, "too many loops or switch inside each other (at most 64)");
        return NULL;
    }
    PieceLoop* loop = &c->loops[c->loop_count++];
    *loop = (PieceLoop){
        .continue_target = continue_target,
        .exit_patch = exit_patch,
        .body_patch = PIECE_NO_JUMP,
        .function_depth = c->depth,
        .tries = c->tries,
    };
    return loop;
}

// ¿Dentro de un bucle de esta función? (un switch no lo es)
bool inLoop(Compiler* c) {
    for (int i = c->loop_count - 1; i >= 0 && c->loops[i].function_depth == c->depth; i--)
        if (!c->loops[i].choice) return true;
    return false;
}

// Al saltar fuera de un try (break, continue) se cierra antes.
static void emitEndTries(Compiler* c, const PieceLoop* loop) {
    for (uint32_t k = c->tries; k > loop->tries; k--) emitOp(c->bc, OP_END_TRY);
}

PieceLoop* loopTop(Compiler* c) {
    return c->loop_count > 0 ? &c->loops[c->loop_count - 1] : NULL;
}

static CodeMark markHere(Compiler* c) {
    return (CodeMark){ c->bc->block, getCurrentOffset(c->bc) };
}

bool endsWith(Compiler* c, CodeMark mark) {
    size_t here = getCurrentOffset(c->bc);
    return mark.at == here && here > 0 && mark.block == c->bc->block &&
           !(c->bc->landing == here && c->bc->landing_block == mark.block);
}

void emitNot(Compiler* c) {
    emitOp(c->bc, OP_NOT);
    c->after_not = markHere(c);
}

void emitReturnValue(Compiler* c) {
    emitReturn(c->bc);
    c->after_return = markHere(c);
}

void logicEnd(Compiler* c, size_t skip) {
    // Los de esta lista los cambia threadLogic: no cuentan como un salto que
    // llega aquí (endsWith), salvo que se pierda uno que acaba en este sitio.
    uint32_t landing_block = c->bc->landing_block;
    size_t landing = c->bc->landing, here = getCurrentOffset(c->bc);
    patchJump(c->bc, skip);
    unsigned slot = c->logic_count++ % PIECE_RECENT_LOGIC;
    bool lost = c->logic_count > PIECE_RECENT_LOGIC && c->logic[slot].block == c->bc->block && c->logic[slot].end == here;
    if (!lost) {
        c->bc->landing_block = landing_block;
        c->bc->landing = landing;
    }
    c->logic[slot].block = c->bc->block;
    c->logic[slot].at = skip;
    c->logic[slot].end = here;
}

// Un salto condicional mira un valor que ya decidió un && o un || que acaba en
// él: if (a && b), if (a || b). Con `a` decidido se sabe adónde va, así que su
// JZ_KEEP pasa a JZ, y su JNZ_KEEP a JNZ, directos a ese sitio. Lo mismo, a su
// vez, con los que acaban en uno de ellos (a && b || c).
//
// Los que llegan a `end` van a if_false o a if_true. EXIT es la salida del
// `if`, que aún no se sabe: se encadenan a *last y los parchea patchJump.
#define EXIT ((size_t)-1)
static void threadLogic(Compiler* c, size_t end, size_t if_false, size_t if_true, size_t* last) {
    int8_t* code = c->bc->buffer->buffer;
    unsigned n = c->logic_count < PIECE_RECENT_LOGIC ? c->logic_count : PIECE_RECENT_LOGIC;
    for (unsigned i = 0; i < n; i++) {
        if (c->logic[i].block != c->bc->block || c->logic[i].end != end) continue;
        size_t at = c->logic[i].at, next = at + BC_JUMP_SIZE;
        uint8_t op = (uint8_t)code[at - 1];
        if (op != OP_JZ_KEEP && op != OP_JNZ_KEEP) continue;   // ya está
        size_t to = op == OP_JZ_KEEP ? if_false : if_true;
        code[at - 1] = op == OP_JZ_KEEP ? OP_JZ : OP_JNZ;
        bc_jump_t offset = 0;
        if (to == EXIT) {
            bc_jump_t back = (bc_jump_t)(*last - at);
            memcpy(code + *last, &back, BC_JUMP_SIZE);
            *last = at;
        } else {
            offset = bcJumpOffset(c->bc, (int64_t)to - (int64_t)next);
        }
        memcpy(code + at, &offset, BC_JUMP_SIZE);
        if (op == OP_JZ_KEEP) threadLogic(c, at - 1, to, next, last);
        else threadLogic(c, at - 1, next, to, last);
    }
}

// Un salto hacia delante, sin destino todavía. JZ detrás de un NOT: JNZ.
size_t emitForwardJump(Compiler* c, uint8_t op) {
    size_t end = getCurrentOffset(c->bc);
    bool negated = op == OP_JZ && endsWith(c, c->after_not);
    if (negated) {
        c->bc->buffer->head--;
        op = OP_JNZ;
    }
    size_t jump = getCurrentOffset(c->bc);
    emitOpJump(c->bc, op, 0);
    size_t field = jump + 1, next = getCurrentOffset(c->bc), last = field;
    if (op == OP_JZ || op == OP_JNZ) threadLogic(c, end, EXIT, next, &last);
    // !(a && b): los que acababan delante del NOT llegan al JNZ.
    if (negated) threadLogic(c, jump, next, EXIT, &last);
    return field;
}

size_t emitElse(Compiler* c, size_t skip) {
    size_t end = emitForwardJump(c, OP_JMP);
    patchJump(c->bc, skip);
    return end;
}

void emitJumpBack(Compiler* c, size_t target) {
    size_t after = getCurrentOffset(c->bc) + 1 + BC_JUMP_SIZE;
    emitJump(c->bc, bcJumpOffset(c->bc, (int64_t)target - (int64_t)after));
}

// El bucle de break/continue: el más interno, si es de esta función. Un
// break también sale de un switch; un continue es del bucle de fuera.
static PieceLoop* loopForJump(Compiler* c, const char* keyword, bool past_switch) {
    PieceLoop* loop = loopTop(c);
    while (past_switch && loop && loop->choice) loop = loop > c->loops ? loop - 1 : NULL;
    if (!loop || loop->function_depth != c->depth) {
        char message[64];
        snprintf(message, sizeof message, "'%s' outside of a loop", keyword);
        piece_error(c, message);
        return NULL;
    }
    return loop;
}

void emitBreak(Compiler* c) {
    PieceLoop* loop = loopForJump(c, "break", false);
    if (!loop) return;
    emitEndTries(c, loop);
    emitJump(c->bc, 0);
    if (loop->break_count == loop->break_capacity) {
        size_t cap = loop->break_capacity ? loop->break_capacity * 2 : 4;
        size_t* grown = realloc(loop->breaks, cap * sizeof *grown);
        if (!grown) { piece_error(c, "out of memory"); return; }
        loop->breaks = grown;
        loop->break_capacity = cap;
    }
    loop->breaks[loop->break_count++] = getCurrentOffset(c->bc) - BC_JUMP_SIZE;
}

// Fuera de las funciones, la variable escondida de un switch es una global:
// al salir se vacía, para no retener el valor hasta el final del programa.
static void switchForget(Compiler* c, const char* name) {
    if (inFunction(c)) return;
    emitPushNull(c->bc);
    emitDeclare(c->bc, name);
}

void emitContinue(Compiler* c) {
    PieceLoop* loop = loopForJump(c, "continue", true);
    if (!loop) return;
    for (PieceLoop* inner = loopTop(c); inner > loop; inner--)
        if (inner->choice) switchForget(c, inner->choice->value);
    emitEndTries(c, loop);
    emitJumpBack(c, loop->continue_target);
}

// Cierra el bucle: la salida y los break saltan a la posición actual.
void loopEnd(Compiler* c) {
    PieceLoop* loop = loopTop(c);
    if (!loop) return;
    if (loop->exit_patch != PIECE_NO_JUMP) patchJump(c->bc, loop->exit_patch);
    for (size_t i = 0; i < loop->break_count; i++) patchJump(c->bc, loop->breaks[i]);
    loopFree(loop);
    c->loop_count--;
}

// --- switch (ver PieceSwitch) ---
static PieceSwitch* switchTop(Compiler* c) {
    PieceLoop* loop = loopTop(c);
    return loop ? loop->choice : NULL;
}

void switchBegin(Compiler* c) {
    Temporary value = emitStoreTemporary(c);
    PieceLoop* loop = loopBegin(c, PIECE_NO_JUMP, PIECE_NO_JUMP);
    if (!loop) return;
    loop->choice = calloc(1, sizeof *loop->choice);
    if (!loop->choice) { piece_error(c, "out of memory"); return; }
    memcpy(loop->choice->value, value.name, sizeof value.name);
    loop->choice->next = loop->choice->fallback = PIECE_NO_JUMP;
}

// Empieza una etiqueta: lo que no valió en el grupo de antes llega aquí.
static void switchLabel(Compiler* c, PieceSwitch* s) {
    if (s->next != PIECE_NO_JUMP) patchJump(c->bc, s->next);
    s->next = PIECE_NO_JUMP;
}

void switchCase(Compiler* c) {
    PieceSwitch* s = switchTop(c);
    if (!s) return;
    switchLabel(c, s);
    emitLoadName(c, s->value);
}

void switchCaseEnd(Compiler* c) {
    PieceSwitch* s = switchTop(c);
    if (!s) return;
    emitOp(c->bc, OP_NEQ);
    emitJumpIfZero(c->bc, 0);
    if (s->match_count == s->match_capacity) {
        size_t cap = s->match_capacity ? s->match_capacity * 2 : 4;
        size_t* grown = realloc(s->matches, cap * sizeof *grown);
        if (!grown) { piece_error(c, "out of memory"); return; }
        s->matches = grown;
        s->match_capacity = cap;
    }
    s->matches[s->match_count++] = getCurrentOffset(c->bc) - BC_JUMP_SIZE;
}

void switchDefault(Compiler* c) {
    PieceSwitch* s = switchTop(c);
    if (!s) return;
    if (s->has_default) piece_error(c, "a switch can only have one default");
    switchLabel(c, s);
    s->has_default = s->labels_default = true;
}

// Acaban las etiquetas y empieza el cuerpo.
void switchBody(Compiler* c) {
    PieceSwitch* s = switchTop(c);
    if (!s) return;
    s->next = emitForwardJump(c, OP_JMP);
    for (size_t i = 0; i < s->match_count; i++) patchJump(c->bc, s->matches[i]);
    s->match_count = 0;
    if (s->labels_default) s->fallback = getCurrentOffset(c->bc);
    s->labels_default = false;
}

void switchEnd(Compiler* c) {
    PieceSwitch* s = switchTop(c);
    // Con default el último, el salto de "ninguno valió" ya cae en su cuerpo.
    if (s && !(s->next != PIECE_NO_JUMP && s->next + BC_JUMP_SIZE == s->fallback)) {
        switchLabel(c, s);
        if (s->fallback != PIECE_NO_JUMP) emitJumpBack(c, s->fallback);
    }
    char value[24] = "";
    if (s) memcpy(value, s->value, sizeof value);
    loopEnd(c);
    if (value[0]) switchForget(c, value);
}

void loopRepeat(Compiler* c) {
    PieceLoop* loop = loopTop(c);
    if (loop) emitJumpBack(c, loop->continue_target);
    loopEnd(c);
}

void forIn(Compiler* c, const char* name) {
    size_t step = getCurrentOffset(c->bc);
    loopBegin(c, step, emitForName(c, name));
}

// for (k, v in o): cada vuelta deja el par en una variable escondida.
void forPair(Compiler* c, KValue key, KValue value) {
    char pair[32];
    snprintf(pair, sizeof pair, "$p%u", c->temporaries++);
    forIn(c, pair);
    const char* names[2] = { token_text(key), token_text(value) };
    for (int i = 0; i < 2; i++) {
        emitLoadName(c, pair);
        emitPushValue(c->bc, kv_int(i));
        emitGetIndex(c->bc);
        declareName(c, names[i]);
    }
}

// for (init; cond; paso): tras la condición, un JMP al cuerpo; el paso va en medio.
void forCondition(Compiler* c, size_t start, bool condition) {
    size_t exit_patch = condition ? emitForwardJump(c, OP_JZ) : PIECE_NO_JUMP;
    size_t body = emitForwardJump(c, OP_JMP);
    PieceLoop* loop = loopBegin(c, getCurrentOffset(c->bc), exit_patch);
    if (!loop) return;
    loop->cond_start = start;
    loop->body_patch = body;
}

void forStepEnd(Compiler* c) {
    PieceLoop* loop = loopTop(c);
    if (!loop) return;
    emitJumpBack(c, loop->cond_start);
    patchJump(c->bc, loop->body_patch);
}

size_t tryBegin(Compiler* c) {
    c->tries++;
    return emitForwardJump(c, OP_TRY);
}

size_t tryEnd(Compiler* c, size_t start) {
    emitOp(c->bc, OP_END_TRY);
    c->tries--;
    return emitElse(c, start);
}
