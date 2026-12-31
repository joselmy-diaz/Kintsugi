# Plugin `parallel`: funciones del script en otros núcleos

```js
!# import "parallel"
var results = await parallel.map(list, (x, i) => heavy(x));   // en orden
var r = await parallel.run(heavy, [a, b]);
parallel.cores();                                            // hilos del grupo (hasta 64)
```

`kit/vm/plugins/parallel.c`. Hay que importarlo (`PLUGIN_MODULES` en
`Interpreter/src/modules/plugins.c`). No vale en el demonio: la VM de un hilo del
grupo no lleva los permisos del script.

## Cómo funciona

- **Hilos**: un grupo de `parallel.cores()` hilos (los núcleos, hasta 64) que
  se crea la primera vez y se para al cerrar el proceso (destructor del
  plugin). Cada hilo tiene su heap de DataCore.
- **El programa**: el bytecode de la VM que llama se serializa en memoria
  (`serializeBcMemory`, una vez por VM y programa) y cada hilo lo carga en su
  propia VM (`vm_create_detached`, sin sitio en root) y ejecuta solo
  `OP_FUNCTIONS`. La VM se queda para el siguiente trabajo del mismo
  programa. No se comparte el `BcStruct`: sus cachés (`fast`, `cells`) y el
  código del JIT son de cada VM.
- **La función**: se busca por su posición en la tabla de funciones (un
  closure, además, con su `__env`). Las nativas no valen (no hace falta: los
  módulos están en root y el trabajo los ve).
- **Los datos**: argumentos, lo que captura el closure y las variables
  globales que son datos (números, textos, arreglos y objetos sin `__call`)
  se copian una vez, compartidos y congelados (`dc_share`). Lo que el trabajo
  cambia no vuelve.
- **El resultado**: cada elemento se comparte al terminar; la espera
  (`WaiterSpec` con `wake_check`; los hilos llaman a `waiter_wake()`) junta
  la lista. La VM que hace `await` recibe una copia propia (`vm_local_copy`
  en `vm_await_take_result`): eso vale para cualquier espera, que antes daba
  arreglos y objetos congelados.
- **Reparto**: `parallel.map` pone el trabajo en `min(elementos, hilos)`
  hilos y cada uno coge el siguiente elemento libre (contador atómico).
- **Dentro de un trabajo** `parallel.*` se ejecuta en el mismo hilo (esperar a
  otros del grupo podría dejarlo sin ninguno libre).
- **Errores**: un error dentro de la función se escribe como siempre (con la
  posición `[pc]`: la copia no lleva las líneas del `.pz`) y ese resultado es
  `null`. `cancel(w)` corta los que estén en marcha (en menos de 1 ms,
  con `stop_requested` de su VM) y deja sin hacer los que falten; al cerrar el
  programa pasa lo mismo. Una espera dentro de un trabajo (`await wait(9)`) no
  se corta.

- **Escalado**: las nativas (`math.*`, `fs.*`) se buscan en root, que es de
  todos los hilos. LOAD_VAR guarda lo que encontró en una caché por hilo
  (válida mientras no cambie `root_version`), así que no toma el candado de
  root en cada llamada; con él, 16 hilos llamando a `math` escalaban ×3 y
  ahora ×6,5 (i7-1360P: 4 núcleos rápidos con 2 hilos y 8 eficientes).

Prueba: `tests/lenguaje/parallel.pz`. Carga de CPU: `examples/stress/cpu.pz`. Guía: `pages/language/parallel.trama` de KintsugiGuide.
