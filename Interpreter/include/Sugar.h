#ifndef SUGAR_H
#define SUGAR_H

// Escritura cómoda que se traduce a la básica antes de compilar, token a
// token (la gramática, los módulos y la VM no saben nada de ella):
//
//   {a, b}                      {a: a, b: b}
//   var {a, b: x, c = 2} = v;   var $d = v; var a = $d.a; var x = $d.b; ...
//   var [a, b, ...r] = v;       var $d = v; var a = $d[0]; ... var r = $d.slice(2);
//   {class: 1}  o.default       la palabra reservada, como un nombre más
//   o?.a                        o.a  (leer un campo de null ya da null), con el . marcado
//   o?.f(x)   o?.[i]            o.f y o [i], con OPTIONAL_DOT delante del ( o el [
//   switch (v) { case a: }      switch y case como palabras clave (fuera son nombres)
//   if (c) f(); else g();       if (c) { f(); } else { g(); }   (también while y for)

#include <stdbool.h>
#include "DataCore.h"

/** Los tokens de un archivo, ya traducidos: un array nuevo. */
KValue sugar_expand(KValue tokens);

#endif
