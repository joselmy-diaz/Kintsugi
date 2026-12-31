// Fuzzer del cargador de bytecode: bytes cualquiera como un .kbc (cabecera
// de DataCore, tabla de funciones, operandos). Es lo que lee la VM de un
// archivo que no compiló ella (docs/implementation/seguridad-memoria.md).
#include "bytecode.h"
#include "logging.h"
#include <stdint.h>
#include <stddef.h>

int LLVMFuzzerInitialize(int* argc, char*** argv) {
    (void)argc; (void)argv;
    log_set_level(LOG_LEVEL_NONE);
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    BcStruct* bc = deserializeBcMemory(data, size, "fuzz.kbc");
    if (bc) freeBcStruct(bc);
    return 0;
}
