# Recarga en caliente: funciones nuevas, variables intactas

Diseño (aún **sin implementar**) para recargar un script en marcha sin
perder su estado: se cargan las funciones modificadas, las variables que ya
existen **no se tocan** y las variables nuevas se crean con su valor inicial.

## Qué hace

```js
// v1, en marcha: el usuario ya agregó tareas y nueva = "pan"
var tareas = ["Comprar pan"];
var nueva = "pan";
function agregar() { tareas = tareas + [nueva]; }
```
cccc`js
// v2, recargada
var tareas = [];                 // ya existe: sigue valiendo ["Comprar pan", ...]
var nueva = "";                  // ya existe: sigue valiendo "pan"
var limite = 10;                 // nueva: se crea con 10
function agregar() {             // cambia: desde ahora corre esta versión
    if (tareas_len < limite) { tareas = tareas + [nueva]; }
}
```

| En el código nuevo | Al recargar |
|---|---|
| `function f` que ya existía | Se reemplaza su código **en el mismo objeto**: todo lo que la guardaba (`onclick={f}`, `trama.window(App)`, `trama.watch(.., f)`, timers) usa la versión nueva |
| `function f` nueva | Se define |
| `var x = ...` que ya existe | **No se toca** (ni se evalúa su valor inicial) |
| `var x = ...` nueva | Se crea con su valor inicial |
| Variable o función que ya no está en el código | Se queda como está (puede haber referencias a ella) |
| Otras sentencias de nivel superior (`console.log`, `trama.window`, `trama.watch`, bucles...) | **No se ejecutan** otra vez: ya se ejecutaron en la primera carga |

- Una función que está corriendo en ese momento termina con su código viejo;
  la siguiente llamada usa el nuevo. El bytecode viejo sigue en memoria, así
  que nada apunta a código liberado.
- Si el programa principal está dentro de un bucle (`while (true) {...}`),
  sigue en ese bucle (código viejo), pero las funciones que llama ya son las
  nuevas.
- Para empezar de cero: `reload NAME --fresh` (lo de hoy: parar y arrancar).




## Cómo funciona

### 1. El compilador añade una "sección de recarga" al `.kbc`

Después del programa normal (y de un `OP_HALT`), el compilador emite una
segunda entrada con solo lo que hace falta al recargar:

```
recarga:
    OP_DEF_FUNC agregar ...          ; cada función (apunta a los mismos cuerpos)
    OP_JUMP_IF_DEFINED limite, +n    ; opcode nuevo: si la global existe, salta
    <valor inicial de limite>
    OP_STORE_VAR limite
    ... (una pareja por cada var de nivel superior)
    OP_HALT
```

Su posición va en la cabecera del `.kbc` (`reload_entry`). Es **un solo
archivo**, así que el token del demonio sigue firmando todo y un `.kbc` viejo
sin `reload_entry` simplemente no se puede recargar en caliente (se hace
`--fresh`).

### 2. La VM aplica la recarga en un punto seguro

- Se pide con una bandera atómica en la VM (`vm->recarga_pendiente`); el hilo
  que ejecuta esa VM la atiende **entre dos quantums** del scheduler (o en el
  bucle de la ventana de Trama), nunca a mitad de una instrucción. Así TSan no
  ve dos hilos tocando la VM.
- El bytecode nuevo se **añade al final** del de la VM (como hace la shell con
  cada entrada; los saltos son relativos) y se ejecuta desde su
  `reload_entry` con la pila y el `pc` guardados; al terminar se restauran
  (como `aplicar_datos` en `modulos.c`).
- `OP_DEF_FUNC` en modo recarga: si en las funciones de esa VM ya hay una con
  ese nombre, **cambia ese mismo `DcUserFunction`** (`bytecode_offset`,
  `param_count`, `param_names`) en vez de crear otro. Es lo que hace que los
  `onclick`, `trama.window(App)` y los timers vean el código nuevo sin
  volver a registrarlos. (El struct es público en `obj.h`; no hace falta
  tocar DataCore.)

### 3. Quién la pide

| Dónde | Cómo |
|---|---|
| Demonio | `kintsugictl install app.pt` sobre un script **en marcha** con la misma serie de token → recarga en caliente. `kintsugictl reload NAME` → recarga en caliente con el `.kbc` instalado. `reload NAME --fresh` → como hoy. |
| Módulos del demonio | Igual: sus datos siguen en su VM (no hace falta el `.kbc` de datos); se vuelven a leer `!# module` / `!# export` por si cambió la lista. |
| Cliente con ventana | `kintsugictl --watch app.pt`: al guardar el `.pt` (o un archivo de `!# include`/`!# import`), recompila, recarga en caliente y **reconstruye la vista**. La ventana no se cierra. |

Si el código nuevo no compila, no se recarga nada: se muestra el error y el
script sigue con la versión anterior.

## Requisito previo: funciones por VM

Hoy `OP_DEF_FUNC` registra las funciones en `root`, compartido por todas las
VM del proceso ("Problema conocido" en [modulos-vm.md](modulos-vm.md)). Con
la recarga en caliente sería peor: cambiar en su sitio la función `f` de un
script podría cambiar la `f` de **otro** script del demonio, apuntando a un
bytecode que no es el suyo. Por eso la fase 0 es mover las funciones a cada
VM. Toca el executor: medir con `tests/rendimiento/medir.sh` antes y después.

## Fases

0. **Funciones por VM** (requisito; arregla también el problema de los
   módulos).
1. **Compilador:** sección de recarga, `reload_entry` en la cabecera y
   `OP_JUMP_IF_DEFINED`.
2. **VM:** `vm_hot_reload(vm, bytecode)`, la bandera atendida en un punto
   seguro y `OP_DEF_FUNC` que cambia la función en su sitio.
3. **Demonio:** `reload` en caliente, `--fresh`, `install` encima de uno en
   marcha; tecla `r` del panel de `status` (y `R` para `--fresh`).
4. **Cliente:** `--watch` con la ventana de Trama.

## Pruebas

- `tests/lenguaje/` (o `tests/e2e/`): v1 cambia variables, se recarga v2 →
  las viejas conservan su valor, las nuevas tienen el inicial, las funciones
  responden con el código nuevo, y un `console.log` de nivel superior no se
  repite.
- Una función guardada en una variable antes de recargar ejecuta el código
  nuevo.
- `tests/demonio/run_demonio.sh`: un contador sigue contando tras `reload`;
  vuelve a 0 con `--fresh`; un módulo conserva sus datos y responde con la
  función nueva; dos scripts con una función del mismo nombre no se pisan.
- `--watch` con `TRAMA_FRAMES`: se cambia el `.pt` mientras la ventana está
  abierta y la captura muestra la vista nueva con el estado viejo.
- ASan y TSan (la bandera y el punto seguro son lo delicado).

## Decisiones abiertas

- Las sentencias de nivel superior que no son `var` ni `function` no se
  vuelven a ejecutar (propuesto). Lo que añadan (un `trama.watch` nuevo, un
  timer nuevo) solo aparece con `--fresh`.
- ¿Una variable que cambió de tipo en el código (era número, ahora el valor
  inicial es un arreglo) se deja como está (propuesto) o se avisa?
