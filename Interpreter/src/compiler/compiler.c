// Compila un programa (Parser.h): junta sus archivos, prepara el estado, pasa los
// tokens a la gramática y enlaza el resultado.
#include "Parser.h"
#include "Modules.h"
#include "MarkupCheck.h"
#include "Preprocessor.h"
#include "compiler.h"
#include <stdio.h>
#include <stdlib.h>

// El único compilador: guarda el resultado hasta parserRelease (o el siguiente
// parserManage), y lo que fija la shell para todas sus entradas.
static Compiler g_compiler;

void piece_error(Compiler* c, const char* message) {
    token_report(KV_NULL, TOKEN_REPORT_ERROR, "%s", message);
    c->failed = true;
}

void compiler_define_global(Compiler* c, const char* name, KValue value) {
    emitPushValue(c->bc, value);
    emitStore(c->bc, name);
    noteDef(c, name);
}

// Suelta lo de una compilación, menos el resultado (bc) y lo que fija quien compila.
static void compiler_reset(Compiler* c) {
    prescan_reset(c);
    functions_reset(c);
    names_reset(c);
    loops_reset(c);
    markup_reset(c);
    c->temporaries = 0;
    c->get_index_end = 0;
    c->last_index.end = 0;
}

// Lo que genera Lemon (parsers/piece.y).
void* PieceParserAlloc(void* (*mallocProc)(size_t));
void PieceParserFree(void* parser, void (*freeProc)(void*));
void PieceParser(void* parser, int kind, KValue token, Compiler* c);

void parserAllFunctionsNamed(bool all) { g_compiler.all_named = all; }
void parserFunctionBase(uint32_t base) { g_compiler.function_base = base; }
void parserSetKnownGlobal(bool (*known)(const char*)) { g_compiler.known = known; }

// Los tokens, a la gramática. Lemon reduce (y se emite) al recibir el token
// siguiente: lo que se emite entonces es del token anterior, así que su línea es la
// de ese. Los tokens sin línea (los que añade !# import) no la cambian.
static void parse(Compiler* c, void* parser, KValue tokens) {
    KValue previous = KV_NULL;
    uint32_t total = dc_array_len(tokens);
    for (uint32_t i = 0; i < total && !c->failed; i++) {
        KValue token = dc_array_get(tokens, i);
        KValue where = kv_is_null(previous) ? token : previous;
        bcSetPosition(c->bc, token_line(where), token_file(where));
        token_report_here(where);
        PieceParser(parser, token_kind(token), token, c);
        previous = token;
    }
    if (!kv_is_null(previous)) {
        bcSetPosition(c->bc, token_line(previous), token_file(previous));
        token_report_here(previous);
    }
    if (!c->failed) PieceParser(parser, 0, KV_NULL, c);   // el final del archivo
    token_report_here(KV_NULL);   // los tokens se sueltan ya
}

DcBuffer* parserManage(KValue thisFile) {
    Compiler* c = &g_compiler;
    KValue tokens = dc_dict_get(thisFile, "tokens");
    if (!dc_is_array(tokens)) {
        fprintf(stderr, "❌ Error: no tokens found in the file\n");
        return NULL;
    }
    KValue file = dc_dict_get(thisFile, "file");
    const char* source = dc_is_string(file) ? dc_string_chars(file) : NULL;
    preprocessorSetSource(source);

    // !# include y !# import: se pegan los tokens de los otros archivos.
    tokens = modules_expand(tokens, source);
    if (!dc_is_array(tokens)) {
        fprintf(stderr, "❌ No bytecode generated: the program has errors\n");
        return NULL;
    }
    if (markup_check_enabled()) markup_check(tokens);
    compiler_reset(c);
    c->bc = initStructureBc("main.kbc", TYPE_PIECE);
    void* parser = PieceParserAlloc(malloc);
    c->failed = !c->bc || !parser;
    if (c->failed) {
        fprintf(stderr, "❌ Error: not enough memory to compile\n");
    } else {
        addImport(c->bc->header, "core", IMPORT_PLUGIN);   // los plugins del núcleo
        piece_prescan(c, tokens);
        parse(c, parser, tokens);
        c->failed |= c->bc->jump_overflow;
    }
    PieceParserFree(parser, free);
    dc_release(tokens);
    if (!c->failed) piece_check_names(c);
    if (!c->failed) c->failed = !piece_link(c);
    compiler_reset(c);   // los cuerpos ya están en el bytecode
    if (c->failed) {
        fprintf(stderr, "❌ No bytecode generated: the program has errors\n");
        parserRelease();
        return NULL;
    }
    c->bc->buffer->tail = 0;   // la VM lee desde el principio
    return c->bc->buffer;
}

bool parserSaveKbc(const char* path) {
    BcStruct* bc = g_compiler.bc;
    if (!bc || !path) return false;
    const char* name = bc->filename;
    size_t tail = bc->buffer->tail;
    bc->filename = path;
    bool ok = serializeBc(bc);
    bc->filename = name;
    bc->buffer->tail = tail;
    // Las líneas, en PATH.map (para los errores al ejecutar el .kbc).
    if (ok) bcDebugSave(bc->debug, (const uint8_t*)bc->buffer->buffer, bc->buffer->head, path);
    return ok;
}

BcDebug* parserTakeDebug(void) {
    BcStruct* bc = g_compiler.bc;
    if (!bc) return NULL;
    BcDebug* debug = bc->debug;
    bc->debug = NULL;
    return debug;
}

void parserRelease(void) {
    freeBcStruct(g_compiler.bc);
    g_compiler.bc = NULL;
}
