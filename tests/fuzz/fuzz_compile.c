// Fuzzer del compilador: un texto cualquiera como programa .pz (escáner,
// directivas, módulos, gramática y emisión). Nada debe romper la memoria;
// un programa con errores solo da "No bytecode generated".
#include "Scanner.h"
#include "Parser.h"
#include "logging.h"
#include <stdint.h>
#include <stddef.h>

int LLVMFuzzerInitialize(int* argc, char*** argv) {
    (void)argc; (void)argv;
    log_set_level(LOG_LEVEL_NONE);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 64 * 1024) return -1;   // textos enormes: solo lentitud
    KValue source = dc_buffer_new(size + 1);
    dc_buffer_write(source, data, size);
    KValue meta = dc_tree_new();
    KValue name = dc_string_new("fuzz.pz");
    dc_dict_put(meta, "file", name);
    dc_release(name);
    scannerAr(meta, source);
    if (parserManage(meta)) parserRelease();
    dc_release(meta);
    dc_release(source);
    return 0;
}
