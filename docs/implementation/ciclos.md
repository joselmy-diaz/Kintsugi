# Liberar los ciclos

Estado (28/12/2026): **hecho en los programas y las ventanas** (fases 1 a 4). Falta el demonio (fase 0), donde está apagado.

## El problema

La memoria va por conteo de referencias: un objeto se libera cuando nadie lo usa. Si dos se
apuntan entre sí, la cuenta nunca llega a cero y se quedan para siempre:

```js
a.back = b; b.next = a;          // dos que se apuntan
p.kids.push({parent: p});        // un hijo que guarda a su padre
o.get = () => o.n;               // una función guardada en el objeto que usa
```

Son unos 600 bytes por vuelta. En un programa corto no se nota; en una ventana abierta horas o en el
demonio, la memoria crece sin parar.

## La solución

Se mantiene el conteo y se añade un recolector **solo para los ciclos**, como en Python:

1. Copia la cuenta de cada arreglo, tabla, objeto y entrada del heap.
2. Resta las referencias que vienen de otros de esa lista.
3. Los que quedan por encima de cero se usan desde fuera (la pila, una variable, C): siguen vivos, con todo
   lo que alcanzan. El resto es basura.

Lo que el recolector no conoce (la pila, un plugin, un waiter) cuenta como «desde fuera», así que
ante la duda no se borra. Lo compartido y lo inmortal no se toca.

- **Cuándo:** al pasar de 50 000 objetos y, después, al doblarse los que quedaron (al cuadruplicarse si
  la última vez liberó menos del 10 %). Se mira al volver de `vm_execute_run`, cada 65 536
  instrucciones, y al volver de lo que llama un plugin; `dc_retain`, `dc_release` y el JIT no cambian.
- **Memoria:** la copia de la cuenta va en `SlotMeta.next_free`, sin uso mientras el objeto vive.

## Qué cuesta

Preset `release`, antes → después.

| Programa | Tiempo | Memoria máxima |
|---|---|---|
| Los de `tests/rendimiento` | igual (±0,1 % de instrucciones) | igual |
| Un `map` con una función muy corta | +0,9 % de instrucciones, +0,3 % de ciclos | igual |
| Arrancar: un `console.log`, 4 módulos, una ventana | igual | igual |
| 300 000 parejas que se apuntan | 406 → 383 ms | 181 → 16 MB |
| 300 000 objetos con una función que los usa | 516 → 531 ms | 204 → 15 MB |
| 200 000 objetos vivos y 1 000 000 de parejas | 1057 → 1223 ms | 525 → 256 MB |
| 1 000 000 de objetos vivos, sin basura (el peor) | +17-19 % de ciclos de CPU | igual |

La **pausa** crece con los objetos vivos (medida en el prototipo, el mismo algoritmo): 4-9 ms con unos 55 000,
14 ms con 300 000 y 59 ms con 1 200 000. Si además hay mucho que liberar, más: hasta 108 ms
con 200 000 vivos y cientos de miles en ciclos (Python 3.14, en el mismo programa, 24 ms). Un fotograma a 60 por segundo dura 16 ms. Trama lo hace tras mostrar
cada fotograma, algo antes de que toque (`dc_collect_idle`); Karakuri va en ese mismo bucle.

## Dónde está

- `kit/DataCore/src/collect.c` y `collect.h`: `dc_collect`, `dc_collect_enable`, `dc_collect_check` y `dc_collect_idle`.
- `kit/vm/src/engine/core.c`: `vm_collect_enable`, `vm_run`, `run_nested` y `nested_end`. La shell, en `ctl/src/shell.c`.
- Trama: `on_shown` en `app.h`.
- `vm.state().objects`: los objetos vivos, para ver si algo no se suelta.
- La VM web usa el recolector del navegador.

Pruebas: `test_collect` (DataCore), `tests/lenguaje/cycles.pz` y `language_collect`, que repite las del lenguaje con
`KINTSUGI_COLLECT_EVERY=100`.

## Lo que no libera

- Los ciclos de un script del demonio y los de las VMs de `parallel` mientras duran.
- Un ciclo que pasa por un objeto de un plugin: su referencia cuenta como de fuera.

## Lo que falta: el demonio (fase 0)

Un heap por VM (`vm->heap`). Hoy los objetos de un script son del heap
del hilo que lo ejecutaba, y varios scripts comparten hilo: recorrer ese heap tocaría objetos que otro hilo está
usando. `vm_step` entraría en el de su VM y saldría al acabar. Las comprobaciones de dueño, hoy apagadas en
`vm_type_register`, se encienden en Debug y dicen qué pasa de una VM a otra sin copiarse, que es lo que puede
alargar el trabajo. De paso, al parar un script se podría liberar todo lo suyo.
