#ifndef KINTSUGI_DEMONIO_CONFINAR_H
#define KINTSUGI_DEMONIO_CONFINAR_H

#include <stdbool.h>

/**
 * Quita al proceso (y a los hilos que cree) lo que el demonio no necesita:
 * no puede ganar privilegios con un exec y, con Landlock, solo escribe en
 * `carpetas` (acaba en NULL) y, sin `ejecutar`, no ejecuta otros programas.
 * También escribe en `compartidas` (o NULL), las que haya: una que falta se salta.
 * Con `dispositivos`, escribe además en los de /dev que le dejen sus permisos, sin crear ni borrar nada allí.
 * Leer sigue igual. Llamar antes de crear hilos.
 *
 * Si el núcleo no tiene Landlock lo dice y sigue (true); false si lo tiene
 * y no se pudo aplicar.
 */
bool kconfinar(const char* const* carpetas, const char* const* compartidas, bool ejecutar, bool dispositivos);

#endif
