#ifndef PARSER_H
#define PARSER_H
#include "DataCore.h"

#include "bytecode.h"

/** Compila thisFile["tokens"] a bytecode. El buffer es del compilador. */
DcBuffer* parserManage (KValue thisFile);
/** Libera el compilador del último parserManage y el buffer que devolvió
 *  (llamar cuando ya no se usa, p. ej. tras guardarlo en un .kbc). */
void parserRelease(void);
/**
 * Para avisar al compilar de los nombres que el programa lee y no existen
 * ('open_fle' is not defined): `known` dice si un nombre existe fuera del
 * programa (root de la VM o un plugin). Sin ella (NULL) no se avisa. En la
 * shell nunca (cada línea se compila sola).
 */
void parserSetKnownGlobal(bool (*known)(const char* name));
/**
 * La información de depuración del último parserManage (tabla pc -> línea y
 * nombres de las locales; bytecode.h), que pasa a ser del que llama
 * (bcDebugFree), o NULL. Solo en memoria: el .kbc no la lleva.
 */
BcDebug* parserTakeDebug(void);
/** true: todas las funciones se registran con su nombre (la shell). */
void parserAllFunctionsNamed(bool all);
/** Shell: cuántas funciones tiene ya la VM (las nuevas se numeran detrás). */
void parserFunctionBase(uint32_t base);
/** Guarda en `path` el bytecode del último parserManage (con su cabecera). */
bool parserSaveKbc(const char* path);

#endif
