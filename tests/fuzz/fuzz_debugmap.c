// Fuzzer del lector de .kbc.map (líneas, funciones y nombres para los
// errores): el .map va junto al .kbc y puede venir de cualquier parte.
// El código es fijo (vacío): el hash tiene que coincidir, así que el fuzzer
// solo pasa de ahí si escribe "code_size":0,"code_hash":2166136261.
#include "bytecode.h"
#include <stdint.h>
#include <stddef.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static const uint8_t code[1] = { 0 };
    BcDebug* d = bcDebugLoadText(code, 0, (const char*)data, size);
    if (d) {
        uint32_t line;
        const char* file;
        bcDebugWhere(d, 0, &line, &file);
        bcDebugNameAt(d, 0);
        bcDebugFunctionAt(d, 0);
        bcDebugFree(d);
    }
    return 0;
}
