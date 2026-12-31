#ifndef KINTSUGI_DIRECTIVES_H
#define KINTSUGI_DIRECTIVES_H

/**
 * Las directivas de un .pz (!# app, !# module, !# export...): el único lector
 * del texto de un archivo. Lo usan el compilador (qué directivas hay), el
 * demonio, `kintsugictl run` y el plugin admin (qué es un script instalado).
 *
 * El demonio las lee del .pz y no de la cabecera del .kbc: el .kbc lo compila
 * quien instala, sin root, y nadie comprueba que salga de ese .pz. Lo que la
 * persona puede leer en el .pz es lo que vale.
 */

#include <stdbool.h>
#include <stddef.h>

#define KDIRECTIVES_EXPORTS_MAX 64
#define KDIRECTIVES_NAME_MAX 64

typedef enum {
    KDIRECTIVE_UNKNOWN = 0,
    KDIRECTIVE_SCRIPT,    // permission, app, module, export, charget, define
    KDIRECTIVE_FILES,     // include, import, connect: las separa antes modules/expand.c
    KDIRECTIVE_PROJECT,   // name, icon, files, dev: solo en project.pz
} KDirectivePlace;

/** Dónde va la directiva de este texto (lo que sigue a "!#", en su línea). */
KDirectivePlace kdirective_place(const char* text, size_t length);

typedef struct {
    bool   app;           // !# app
    bool   module;        // !# module, sin nada detrás
    char   unknown[KDIRECTIVES_NAME_MAX];   // la primera que no existe; "" si no hay
    char   exports[KDIRECTIVES_EXPORTS_MAX][KDIRECTIVES_NAME_MAX];
    size_t n_exports;
    bool   exports_cut;   // había más de KDIRECTIVES_EXPORTS_MAX
    bool   audience;      // algún !# export dice para quién es (for users)
} KDirectives;

/**
 * Lee las directivas de un .pz: las que empiezan una línea fuera de un
 * comentario. El compilador ve además las que van detrás de código y no ve las
 * de dentro de un texto de varias líneas: al instalar se comparan las dos
 * lecturas y, si no dicen lo mismo, no se instala (ctl/daemon.pz).
 */
void kdirectives_read(const char* text, size_t length, KDirectives* out);

#endif // KINTSUGI_DIRECTIVES_H
