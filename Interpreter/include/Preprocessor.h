#ifndef PREPROCESSOR_H
#define PREPROCESSOR_H

#include <stdbool.h>
#include "DataCore.h"

typedef struct Compiler Compiler;   // src/compiler/compiler.h

// Tipos de directivas soportadas por el preprocesador
typedef enum {
    DIRECTIVE_CHARGET = 0,
    DIRECTIVE_DEFINE,
    DIRECTIVE_PERMISO,  // !# permission state.read "sensors.*"
    DIRECTIVE_MODULE,   // !# module, !# export a, f y !# app: los lee el demonio del .pz
    DIRECTIVE_UNKNOWN   // no llega aquí: preprocessorCheckDirective para la compilación
} DirectiveType;

// Representación interna de una directiva de compilador
typedef struct Directive {
    DirectiveType type;
    char *command;        // Línea completa de la directiva
    char *file_path;      // Ruta al archivo (si aplica)
    char *variable_name;  // Nombre de variable (si aplica)
    char *value;          // Valor literal (para define)
    bool processed;       // Marcador de ejecución
} Directive;

// Preprocesa el array de tokens, ejecuta directivas y elimina
// los tokens de tipo TOKEN_COMPILER_DIRECTIVE del stream.
// La operación es in-place sobre el array recibido.
// Ejecuta la directiva de un token TOKEN_COMPILER_DIRECTIVE.
void preprocessDirectives(KValue token, Compiler* compiler);
/** false, con el error ya mostrado, si la directiva no existe o es de project.pz: no se compila. */
bool preprocessorCheckDirective(const char* text);
// Archivo fuente que se compila (para resolver rutas "./" y "../").
void preprocessorSetSource(const char* source_file);

// Permisos declarados con `!# permission NOMBRE "ALCANCE"` en el archivo que se
// compila (y en lo que incluye). Se vacían con preprocessorSetSource.
// El alcance es "" si la directiva no lo lleva.
size_t      preprocessorPermisoCount(void);
/** true si el archivo compilado tiene !# module (es un módulo del demonio). */
bool        preprocessorIsModule(void);
/** true si el archivo compilado tiene !# app (se abre con kintsugictl run). */
bool        preprocessorIsApp(void);
const char* preprocessorPermiso(size_t i, const char** alcance);


#endif // PREPROCESSOR_H
