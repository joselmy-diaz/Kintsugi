// Qué dan los plugins instalados, sin abrirlos: carpetas y descriptores.
//
// Cada plugin que hay que importar y no es de Kintsugi deja junto a su
// libNOMBRE.so un archivo de texto NOMBRE.plugin: una clave y un valor por
// línea, con # los comentarios. Un complemento que solo añade órdenes o
// plantillas a kintsugictl deja uno igual, sin `module` ni biblioteca.
//
//   module hello        el módulo que da (uno, obligatorio): !# import "hello"
//   window yes          los programas que lo usan abren una ventana
//   markup yes          las etiquetas de un script (<row/>) son llamadas a su
//                       función `element`
//   confined yes        vale en un módulo que solo ve sus carpetas (kintsugictl module):
//                       no abre programas ni la red, y sus archivos son esos
//   opens .page         abre los archivos que acaban así (KFN_PLUGIN_OPEN,
//                       kintsugi_plugin_api.h): kintsugictl x.page. Se puede repetir
//   by_name load        su función `load` busca funciones del programa por su
//                       nombre; un programa que la usa los guarda todos. Con
//                       `text` detrás (by_name window text), solo si la llama
//                       con un texto literal. Se puede repetir
//   order hello hello/say.pz Says hello
//                       `kintsugictl hello ARGS...` ejecuta ese programa: un .pz, un
//                       .kbc o un ejecutable, con la ruta desde el descriptor.
//                       Detrás, lo que dice la ayuda. Se puede repetir
//   template window hello/template An app with a window
//                       `kintsugictl init --template window` copia esa carpeta.
//                       Se puede repetir
//
// Las claves que no se conocen se ignoran (son de versiones futuras). Un
// descriptor mal formado no cuenta: plugin_info_problem dice por qué.
//
// Las carpetas son las de KINTSUGI_PLUGIN_PATH (separadas por ':') y después
// PLUGINS_DIR; si dos descriptores dan el mismo módulo,
// la misma orden o la misma plantilla, vale el primero (qué
// biblioteca se abre: plugin_autoload.h). El
// demonio y el instalador no usan nada de aquí: solo PLUGINS_DIR.
//
// Todo se lee una vez por proceso, la primera vez que se pregunta, y ya no
// cambia: se puede llamar desde cualquier hilo.
#ifndef PLUGIN_INFO_H
#define PLUGIN_INFO_H

#include <stdbool.h>
#include <stddef.h>

#define PLUGIN_NAME_SIZE 32      // nombres de hasta 31 letras
#define PLUGIN_MAX_LIST 8        // líneas `opens`, y `by_name`, de un descriptor

typedef struct {
    char   module[PLUGIN_NAME_SIZE];
    bool   window;
    bool   markup;
    bool   confined;
    char   opens[PLUGIN_MAX_LIST][PLUGIN_NAME_SIZE];     // con su punto
    size_t opens_count;
    char   by_name[PLUGIN_MAX_LIST][PLUGIN_NAME_SIZE];
    bool   by_name_text[PLUGIN_MAX_LIST];                // solo con un texto literal
    size_t by_name_count;
    char   name[PLUGIN_NAME_SIZE];   // el del archivo: lib<name>.so
    bool   shadowed;             // otro descriptor anterior da el mismo módulo
    char*  file;                 // la ruta del descriptor
} PluginInfo;

/** Lo que un descriptor añade a kintsugictl: una orden o una plantilla de init. */
typedef struct {
    char  name[PLUGIN_NAME_SIZE];
    char* path;      // el programa o la carpeta, desde la carpeta del descriptor
    char* summary;   // lo que dice la ayuda
} PluginExtra;

/** Letras minúsculas, cifras, '_' y '-', de 1 a PLUGIN_NAME_SIZE - 1. */
bool plugin_name_valid(const char* name);

// --- Carpetas (no lee ningún descriptor) ---

size_t      plugin_dir_count(void);
/** La carpeta i, por orden de búsqueda; NULL si no hay tantas. */
const char* plugin_dir(size_t i);
/** La ruta de lib<name>.so en la primera carpeta que lo tiene. Si no está en
 *  ninguna: false, y en `out` la ruta que tendría en PLUGINS_DIR ("" si el
 *  nombre no vale o la ruta no cabe). */
bool plugin_find_library(const char* name, char* out, size_t size);

// --- Descriptores ---

/** Todos, también los tapados (`shadowed`): otras compilaciones de un plugin. */
size_t            plugin_info_count(void);
const PluginInfo* plugin_info(size_t i);
/** El descriptor que da el módulo, o NULL. */
const PluginInfo* plugin_info_module(const char* module);
/** El descriptor del plugin que abre los archivos como `path` (`opens`), o NULL. */
const PluginInfo* plugin_info_opens(const char* path);
/** Las órdenes y las plantillas que añaden, sin repetir nombre; NULL al acabar. */
const PluginExtra* plugin_info_order(size_t i);
const PluginExtra* plugin_info_template(size_t i);
/** Los descriptores que no se usan: "ruta: motivo" (en inglés); NULL al acabar. */
const char*       plugin_info_problem(size_t i);

#endif // PLUGIN_INFO_H
