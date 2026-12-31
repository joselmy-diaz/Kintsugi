// kintsugi-compile: compila un .pz a .kbc (y su .map) durante el build, para
// meter programas ya compilados dentro de kintsugictl: ctl/ctl.pz y
// ctl/daemon.pz. No se instala.
//   kintsugi-compile ENTRADA.pz SALIDA.kbc [NOMBRE]
// NOMBRE es el archivo que dirán los errores (por defecto, la ruta de entrada).
// No carga plugins ni arranca la VM: el compilador solo los nombra.
#include "Scanner.h"
#include "Parser.h"
#include "logging.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char* argv[]) {
    if (argc < 3 || argc > 4) {
        fprintf(stderr, "Usage: kintsugi-compile INPUT.pz OUTPUT.kbc [NAME]\n");
        return 2;
    }
    log_init();
    log_set_level(LOG_LEVEL_ERROR);
    KValue source = dc_buffer_new(4096);
    if (!dc_buffer_read_file(source, argv[1])) {
        fprintf(stderr, "kintsugi-compile: could not read %s\n", argv[1]);
        dc_release(source);
        return 1;
    }
    KValue meta = dc_tree_new();
    KValue name = dc_string_new(argc == 4 ? argv[3] : argv[1]);
    dc_dict_put(meta, "file", name);
    dc_release(name);
    scannerAr(meta, source);
    int status = 1;
    if (parserManage(meta)) {
        status = parserSaveKbc(argv[2]) ? 0 : 1;
        if (status) fprintf(stderr, "kintsugi-compile: could not write %s\n", argv[2]);
        parserRelease();
    }
    dc_release(meta);
    dc_release(source);
    return status;
}
