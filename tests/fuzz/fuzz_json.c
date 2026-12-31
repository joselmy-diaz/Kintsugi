// json_parse: lo lee el demonio de su socket (argumentos de write y
// module_call) y la VM de archivos y módulos. También json_write del
// resultado. Aquí apareció el hallazgo 3 (docs/implementation/seguridad-memoria.md).
#include <stddef.h>
#include <stdint.h>
#include "DataCore.h"
#include "utils/json.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static int iniciado = 0;
    if (!iniciado) {
        dc_init();
        iniciado = 1;
    }
    KValue v = KV_NULL;
    char err[128];
    if (json_parse((const char*)data, size, &v, err, sizeof err)) {
        JsonBuf b;
        json_buf_init(&b);
        json_write(&b, v);
        json_buf_free(&b);
        dc_release(v);
    }
    return 0;
}
