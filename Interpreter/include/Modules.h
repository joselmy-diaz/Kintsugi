#ifndef MODULES_H
#define MODULES_H

// Varios archivos en un programa: se resuelven antes de parsear, sobre los
// tokens, así que el compilador y la VM no necesitan saber nada de ellos.
//
//   !# include "./botones.pz"
//       Pega los tokens del archivo en ese punto: lo que define queda global,
//       como si estuviera escrito ahí. Cada archivo se incluye una sola vez.
//
//   !# import "./util.pz" in util      (sin "in", el nombre del archivo)
//       Carga el archivo con su propio espacio de nombres. Sus nombres de
//       nivel superior (funciones y variables) se renombran a nombres ocultos
//       ($1$doble) para que no choquen con los del programa. util.x se
//       reescribe a $1$x (siempre el valor actual, sin coste en la VM);
//       util.x = v es un error, y si el archivo tiene !# export solo se ve
//       lo exportado. util solo, como valor, es el objeto {doble: $1$doble,
//       ...} con lo exportado. Sus !# module, !# export y !# app no pasan al
//       programa. Un archivo importado varias veces se carga una sola.
//
//   !# import "time" in clock   /   !# import "fs"
//       Un nombre solo (sin .pz ni ./) es un módulo de Kintsugi: uno de la
//       biblioteca (lib/*.pz, kintsugi_lib.h) o un plugin que hay que
//       importar: los de Kintsugi (fs, ffi, vm, daemon...) y los que dice el
//       descriptor de cada plugin instalado (plugin_info.h). Si no está, es
//       un error. Un archivo lleva .pz o ruta.
//
// Las rutas relativas son relativas al archivo que contiene la directiva.

#include <stdbool.h>
#include "DataCore.h"

/**
 * Devuelve un array nuevo con los tokens de `tokens` y las directivas
 * include/import ya expandidas (el resto de directivas se dejan). `source`
 * es la ruta del archivo de `tokens` (o NULL: rutas relativas al directorio
 * actual). Si hay un error lo escribe en stderr y devuelve KV_NULL.
 */
KValue modules_expand(KValue tokens, const char* source);

/** Para quién es un !# export ("a, b for users"): "everyone", "users", "" si no lo
 *  dice o no es un export, o NULL si está mal escrito. */
const char* modules_export_audience(const char* text);

/**
 * fs, ffi, vm, daemon y los de otros plugins hay que importarlos (!# import "fs");
 * en la shell no (true: la shell, que no lo exige).
 */
void modules_set_shell(bool shell);
/** true si se compila para la shell (modules_set_shell). */
bool modules_is_shell(void);

/**
 * Módulos del demonio que conecta el último programa expandido
 * (!# connect "global" in g  o  !# connect "./global.pz" in g).
 * modules_connect_path da la ruta absoluta del .pz, o "" si se conectó por
 * nombre. Al instalar el programa, sus .pz se instalan antes como módulos.
 */
size_t      modules_connect_count(void);
/** project.pz aplicado al último programa expandido (ruta real), o NULL. */
const char* modules_project_file(void);
/** Lo que dice ese project.pz de la app, para instalarla: su nombre en el
 *  menú (!# name) y la ruta absoluta de su icono (!# icon; puede no existir).
 *  NULL si no lo dice. */
const char* modules_app_name(void);
const char* modules_app_icon(void);
/** Los archivos y carpetas que la app necesita instalada (!# files), como se
 *  escribieron: relativos a project.pz. */
size_t      modules_app_file_count(void);
const char* modules_app_file(size_t i);
/** !# dev "ask" | "reinstall" | "warn" de ese project.pz: qué hacer al abrir
 *  el programa instalado si sus archivos cambiaron. NULL si no lo dice. */
const char* modules_dev_mode(void);
/**
 * Los archivos que leyó la última compilación además del principal (rutas
 * reales): include, import, project.pz y charget; sin los de la biblioteca.
 * Vale también si la compilación falló: los que llegó a leer.
 */
size_t      modules_source_count(void);
const char* modules_source(size_t i);
/** Apunta un archivo leído (lo usa charget). Solo el hilo que compila. */
void        modules_note_source(const char* path);
/** true si el último programa expandido importa un módulo que abre ventanas
 *  (`window yes` en su descriptor): su entrada del menú no necesita terminal. */
bool        modules_uses_window(void);
/** true si dice quién lo llama (!# export ... for) o usa accounts: un módulo así atiende a
 *  un navegador, no a los scripts del demonio. */
bool        modules_has_people(void);
const char* modules_connect_module(size_t i);
const char* modules_connect_path(size_t i);

// Lo que dicen los descriptores de los plugins que importa el último programa
// expandido (plugin_info.h):

/** `function` de `module` busca funciones del programa por su nombre
 *  (`by_name`); `text`: se la llama con un texto literal. */
bool        modules_by_name(const char* module, const char* function, bool text);
/** El módulo cuya función `element` da las etiquetas (`markup yes`): el que
 *  importa el programa o, si no, el instalado. NULL si no hay ninguno. */
const char* modules_markup(void);

#endif // MODULES_H
