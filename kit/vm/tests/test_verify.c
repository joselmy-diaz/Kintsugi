// Verificador de bytecode (src/verify.c).
//   test_verify            programas hechos a mano, buenos y rotos
//   test_verify A.kbc ...  todos tienen que cargarse (sin ejecutarlos)
#include "bytecode.h"
#include "VMInstruction.h"
#include "logging.h"
#include <stdio.h>
#include <string.h>

static int failures;

// `expected`: parte del motivo, o NULL si el programa vale.
static void check(const char* name, const uint8_t* code, size_t len, const char* expected) {
    BcStruct bc = { 0 };
    bc.buffer_obj = dc_buffer_new(len + 1);
    bc.buffer = dc_buffer_ptr(bc.buffer_obj);
    dcb_write(bc.buffer, code, len);
    char why[160];
    bool ok = bcVerify(&bc, why, sizeof why);
    bool right = expected ? !ok && strstr(why, expected) != NULL : ok;
    printf("  %s %s%s%s\n", right ? "ok  " : "FAIL", name, ok ? "" : ": ", why);
    if (!right) failures++;
    dc_release(bc.buffer_obj);
}
#define CHECK(name, expected, ...) do { \
        const uint8_t code_[] = { __VA_ARGS__ }; \
        check(name, code_, sizeof code_, expected); \
    } while (0)

#define I32(n) (uint8_t)(n), (uint8_t)((uint32_t)(n) >> 8), (uint8_t)((uint32_t)(n) >> 16), (uint8_t)((uint32_t)(n) >> 24)
#define U16(n) (uint8_t)(n), (uint8_t)((n) >> 8)
// Una función sin parámetros; el código principal (n bytes) va delante de su cuerpo.
#define TABLE1(n) OP_FUNCTIONS, U16(1), I32(n), 0, 0

static void handmade(void) {
    CHECK("push and pop", NULL, OP_PUSH_NULL, OP_POP);
    CHECK("jump to the end", NULL, OP_JMP, I32(0));
    CHECK("loop", NULL, OP_PUSH_NULL, OP_JZ, I32(5), OP_JMP, I32(-11));
    CHECK("a || b", NULL, OP_PUSH_NULL, OP_JNZ_KEEP, I32(1), OP_PUSH_NULL, OP_POP);
    CHECK("if (!a)", NULL, OP_PUSH_NULL, OP_JNZ, I32(2), OP_PUSH_NULL, OP_POP);
    CHECK("a ** b", NULL, OP_PUSH_NULL, OP_PUSH_NULL, OP_POW, OP_POP);
    CHECK("function with a local", NULL, TABLE1(9), OP_LOAD_FN, U16(0), OP_POP, OP_JMP, I32(7),
          OP_ENTER, U16(1), OP_LOAD_LOCAL, U16(0), OP_RETURN);

    CHECK("unknown opcode", "unknown opcode 0xFF", 0xFF);
    CHECK("NOP, which no longer exists", "unknown opcode 0x4A", 0x4A);
    CHECK("** with one value", "takes 2 values", OP_PUSH_NULL, OP_POW);
    CHECK("pop on an empty stack", "takes 1 values and the stack has 0", OP_POP);
    CHECK("call without arguments", "takes 4 values", OP_PUSH_NULL, OP_CALL, 3);
    CHECK("f(...x)", NULL, OP_PUSH_NULL, OP_PUSH_NULL, OP_CALL_SPREAD, 1, 1, OP_POP);
    CHECK("f(...x) without its values", "takes 3 values", OP_PUSH_NULL, OP_CALL_SPREAD, 2, 1);
    CHECK("f(...x) with a cut map", "is cut", OP_PUSH_NULL, OP_CALL_SPREAD, 9, 1);
    CHECK("cut operand", "is cut", OP_JMP, 1, 0);
    CHECK("cut constant", "bad operand", OP_PUSH_OBJ);
    CHECK("reference before the program", "bad operand", OP_PUSH_OBJ, BC_OPERAND_REF, 9);
    CHECK("jump before the program", "out of the program", OP_JMP, I32(-100));
    CHECK("jump after the program", "out of the program", OP_JMP, I32(1));
    CHECK("jump into an instruction", "middle of an instruction", OP_JMP, I32(-3));
    CHECK("overlapping instructions", "overlap", OP_PUSH_NULL, OP_JZ, I32(1), OP_JMP, I32(0), OP_REST);
    CHECK("two stack heights", "the stack has", OP_PUSH_NULL, OP_JZ, I32(1), OP_PUSH_NULL, OP_REST);
    CHECK("an opcode that no longer exists", "unknown opcode 0x21", 0x21, 0);
    CHECK("local outside a function", "no local 0", OP_LOAD_LOCAL, U16(0));
    CHECK("missing function", "no function 7", OP_LOAD_FN, U16(7));
    CHECK("second function table", "second function table", OP_REST, OP_FUNCTIONS, U16(0));
    CHECK("body without ENTER", "does not start with ENTER", TABLE1(5), OP_JMP, I32(3), OP_REST, OP_REST, OP_REST);
    CHECK("body before the table", "does not start with ENTER", TABLE1(-4), OP_REST);
    CHECK("local out of range", "no local 1", TABLE1(5), OP_JMP, I32(7),
          OP_ENTER, U16(1), OP_LOAD_LOCAL, U16(1), OP_RETURN);
    CHECK("function takes the caller's values", "takes 1 values", TABLE1(5), OP_JMP, I32(6),
          OP_ENTER, U16(0), OP_POP, OP_PUSH_NULL, OP_RETURN);
    CHECK("function without RETURN", "without RETURN", TABLE1(5), OP_JMP, I32(3), OP_ENTER, U16(0));
    // TRY: al catch se llega con el error en la pila y el try cerrado.
    CHECK("try / catch", NULL, OP_TRY, I32(6), OP_END_TRY, OP_JMP, I32(1), OP_POP);
    CHECK("throw", NULL, OP_TRY, I32(2), OP_PUSH_NULL, OP_THROW, OP_POP);
    CHECK("END_TRY without a TRY", "END_TRY without a TRY", OP_END_TRY);
    CHECK("END_TRY twice", "END_TRY without a TRY", OP_TRY, I32(2), OP_END_TRY, OP_END_TRY, OP_POP);
    CHECK("cut TRY", "is cut", OP_TRY, 1);
    CHECK("catch outside the program", "out of the program", OP_TRY, I32(99));
    CHECK("the catch forgets the error", "the stack has", OP_TRY, I32(0), OP_END_TRY, OP_REST);
    CHECK("a try closed on one path only", "depending on the path",
          OP_TRY, I32(9), OP_PUSH_NULL, OP_JZ, I32(1), OP_END_TRY, OP_REST, OP_REST, OP_POP);
    CHECK("main enters a function", "another function", TABLE1(0), OP_ENTER, U16(0), OP_PUSH_NULL, OP_RETURN);
}

int main(int argc, char** argv) {
    log_set_level(LOG_LEVEL_ERROR);
    if (argc == 1) handmade();
    for (int i = 1; i < argc; i++) {
        BcStruct* bc = deserializeBc(argv[i]);
        if (bc) freeBcStruct(bc);
        else failures++;
    }
    printf("%s (%d failures)\n", failures ? "FAIL" : "OK", failures);
    return failures ? 1 : 0;
}
