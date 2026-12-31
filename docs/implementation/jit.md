# Plan: JIT, código máquina para la VM

Que la VM traduzca a código máquina, mientras corre, las funciones y bucles
que más se usan. Los scripts, el formato `.kbc` y los plugins no cambian:
solo van más rápido. Es un plan por fases; cada una se puede terminar,
medir y dejar en `master` sin depender de la siguiente.

## Objetivo

| | Hoy | Fase 1 | Fase 2 | Fase 4 |
|---|---|---|---|---|
| Total `medir.sh` (VM) | 1657 ms | ~1100 ms | ~600 ms | < 350 ms |
| Frente a Python | 2,0× | ~1,4× | ~0,8× | < 0,5× |

(Medido en release, `tests/rendimiento/medir.sh 3`, el 13/12/2026:
aritmetica 406, arreglos 111, bucle 546, cadenas 51, llamadas 256,
objetos 177, recursion 110 ms. Las cifras de las fases son metas, no
medidas.)

**No es objetivo:** compilar a un ejecutable (AOT), ensamblador dentro de los
scripts, ni cambiar la semántica del lenguaje. El intérprete sigue siendo la
referencia: todo lo que haga el JIT debe dar el mismo resultado.

## Punto de partida: cómo ejecuta hoy la VM

- **Pila** de `KValue` (`vm->stack`), **locales por posición**
  (`vm->locals`, `OP_ENTER`/`LOAD_LOCAL`/`STORE_LOCAL`) y **globales** en un
  diccionario, con la celda de cada variable recordada (`BcVarCell`).
- **Executor** con *computed goto* (`kit/vm/src/engine/executor.c`; lo poco
  frecuente de cada opcode, en `slow_paths.c`). En cada instrucción:
  - lee el opcode y los operandos del `DcBuffer` (`READ_U8`, `dcb_read`); los
    operandos constantes van a una caché por posición (`vm_read_operand_cached`),
    pero aun así se consulta en cada paso;
  - `dispatch_done` comprueba `running`, `budget`, `end`, `buf->head` y
    `call_depth` antes de la siguiente.
- **Valores KV64** (NaN-boxing, `kit/DataCore/include/kvalue_kv64.h`): un
  double tal cual, o etiqueta + carga: `null/true/false`, **entero de 48 bits**
  y *handle* de objeto. `dc_retain`/`dc_release` son llamadas a DataCore
  (`arena.h`) **también para números**.
- **Aritmética** genérica (`vm_math` en `math.c`): mira tipos, desborde
  (pasa a double) y la división como en JavaScript.
- **Restricciones que el JIT debe respetar:**
  - el scheduler ejecuta cada VM por **tandas** (`budget` instrucciones) y
    los módulos del demonio miran el reloj cada 1024 (corte a los 5 s);
  - la shell y los datos de módulos **añaden bytecode al final**, y la
    recarga en caliente podría **cambiar cuerpos de funciones** (sin hacer;
    los cuerpos van seguidos, sin espacio libre entre ellos);
  - varias VM en varios hilos (workers del scheduler, demonio);
  - una función nativa puede volver a entrar en la VM (`vm_call`).

**Dónde se va el tiempo:** medido en la fase 0 (abajo). En resumen: el
despacho entre instrucciones, leer y escribir globales, y llamar; en los
programas con objetos y cadenas, crear y destruir esos valores (DataCore),
que el JIT no arregla.

## Resultados de la fase 0 (13/12/2026)

Con `cmake --preset profile` y `tests/rendimiento/perfil.sh`: recuento exacto
de cada opcode y tiempo por muestreo (SIGPROF). En cada instrucción solo se
escribe una variable del hilo, y el programa va un 4 % más lento que en
release, así que los porcentajes valen. Los ns son con el portátil en
batería (`powersave`, ~1,7× más lento que enchufado; ver abajo): sirven para
comparar opcodes entre sí, no con otras medidas.

| Programa | ns/instr. | Despacho | Lo que más pesa |
|---|---|---|---|
| bucle (globales) | 23,5 | 25 % | `LOAD_VAR` 35 % (27 ns), `STORE_VAR` 15 %, `ADD` 9 % |
| locales (el mismo, en una función) | 13,5 | **46 %** | `ADD` 18 %, `LOAD_LOCAL` 12 % (4 ns) |
| aritmetica | 25,3 | 25 % | `LOAD_VAR` 26 %, `ADD` 10 %, `STORE_VAR` 9 % |
| llamadas | 23,9 | 27 % | `LOAD_VAR` 25 %, `STORE_VAR` 13 %, `CALL` 9 % (38 ns) |
| recursion | 20,3 | 36 % | `CALL` 18 % (39 ns), `RETURN` 8 %, `LOAD_FN` 8 % |
| campos | 37,9 | 11 % | `LOAD_VAR` con campos 46 % (49 ns), `SET_ITEM` 21 % (138 ns) |
| forin | 14,6 | 31 % | `FOR_LOCAL` 26 % (23 ns), `ADD` 23 % |
| objetos | 50,8 | 9 % | `DECL_VAR` 25 % (libera el objeto anterior), `MAKE_OBJECT` 21 % |
| cadenas | 92,3 | 9 % | `ADD` de cadenas 61 % (281 ns), `EQ` de cadenas 9 % |
| arreglos | 63,0 | 7 % | `ADD` de arreglos 34 % (copia entera), `FOR` por nombre 34 % |

Conclusiones:

1. **El despacho** (`dispatch_done` + leer el opcode del `DcBuffer`) es el
   25–46 % del tiempo. Cuando el acceso a variables es rápido (locales), es lo
   que más pesa. Lo quitan la fase 1 (comprobar solo en saltos hacia atrás y
   llamadas) y el JIT (no hay despacho).
2. **Las globales son caras:** `LOAD_VAR` cuesta 27 ns aun con la celda
   recordada (`BcVarCell`), 6 veces más que `LOAD_LOCAL`. En su camino rápido
   decodifica tipo y operando, comprueba que la ruta sea un arreglo y llama
   varias veces a DataCore (`dc_array_len`, `dc_array_get`, `dc_retain`),
   que valida el *handle* en cada una. Los programas de nivel superior pasan
   un 35–50 % aquí. La fase 1 debe guardar la celda y la longitud de la ruta
   ya resueltas en la instrucción predecodificada.
3. **Llamar** cuesta unos 40 ns (`CALL`) más `RETURN` y `LOAD_FN`: la fase 4
   (llamadas directas) importa para la recursión.
4. **Lo que el JIT no arregla:** crear y destruir objetos y cadenas
   (`MAKE_OBJECT`, liberar en `DECL_VAR`, concatenar) y `a + [x]`, que copia
   el arreglo entero (`arreglos.pt` es cuadrático). Eso depende de DataCore
   (otro repositorio) y de añadir `push` al lenguaje, no del JIT.
5. **Arrancar cuesta 58 ms** (programa vacío), y 37 de ellos son cargar
   `libtrama.so`, que arrastra 143 bibliotecas (SDL, FFmpeg, ThorVG), aunque
   el script no use Trama. Es casi todo el tiempo de `cadenas` y la mitad del
   de `arreglos`. Cargar los plugins al primer uso es una mejora aparte del
   JIT, pequeña y para todos los scripts (también la shell).
6. **Descartado:** el scheduler (tandas de 64 instrucciones) no influye en
   estas medidas, porque `vm_run` ejecuta sin tandas.

**Energía:** las medidas de antes (1657 ms en total) son con el portátil
enchufado; con batería el mismo `medir.sh` da 2873 ms. La relación con Python
casi no cambia (2,0×), así que hay que comparar siempre en las mismas
condiciones o mirar la columna vm/python. Programas nuevos con batería:
locales 608 ms (2,9× Python), campos 693 (2,9×), forin 151 (2,9×).

## Decisiones de diseño

### 1. El código compilado usa el mismo estado que el intérprete

El código máquina trabaja sobre `vm->stack`, `vm->locals`, `vm->sp` y los
mismos call frames, y al salir deja `vm->pc` en una instrucción. Así:

- **Entrar a mitad** de un bucle (OSR, *on-stack replacement*) es saltar a la
  etiqueta de esa instrucción: el estado ya está donde el código lo espera.
- **Volver al intérprete** en cualquier instrucción es escribir `vm->pc` y
  retornar: sirve para errores, para lo que el JIT no sabe compilar, para que
  el scheduler cambie de VM y para las guardas que fallan.
- No hace falta *deoptimización* con mapas de registros, que es lo más
  difícil de los JIT optimizadores. Las fases 2 y 3 son seguras por
  construcción.
- La fase 4 guarda valores en registros dentro de un bloque y los vuelca a
  la pila antes de cualquier salida.

### 2. Generador de código: sljit

| Opción | A favor | En contra |
|---|---|---|
| Emisor propio de x86-64 | Sin dependencias | Solo una arquitectura; mucho código delicado |
| DynASM (LuaJIT) | Muy usado, rápido | Preprocesador en Lua en la compilación |
| **sljit** (PCRE2) | C puro, pequeño, x86-64 / arm64 / riscv / ppc, maduro | API de bajo nivel (hay que escribir cada plantilla) |
| MIR | Optimiza (registros, inlining), C | Más grande; más lento compilando |
| LLVM / libgccjit | Optimizaciones de verdad | Enorme; compila lento; dependencia pesada |
| Copy-and-patch (CPython 3.13) | Código muy bueno sin escribir ensamblador | Necesita Clang/LLVM para generar las plantillas |

**Recomendado: sljit**, traído con `FetchContent` como ThorVG y opcional
(`KINTSUGI_JIT=ON`; sin él solo hay intérprete). MIR queda como opción para la
fase 4 si sljit se queda corto.

### 3. Qué se compila

- **Funciones**: desde `OP_ENTER` hasta el final de su cuerpo (la tabla
  `OP_FUNCTIONS` da los límites).
- **Bucles del nivel superior**: desde la cabecera del bucle, entrando por
  OSR. En los programas de `medir.sh` todo el tiempo está en bucles de nivel
  superior, así que sin esto el JIT no se notaría.
- Lo que no se sabe compilar (al principio: `OP_FOR` por nombre, `DEF_FUNC`
  de bytecode v6...) sale al intérprete en esa instrucción y vuelve a entrar
  después.

### 4. Plataformas y modelos

- Solo el modelo de valores **KV64** (el JIT conoce sus bits); con ID32,
  intérprete.
- **x86-64 Linux** primero; **aarch64** en cuanto sljit lo dé por probado.
- Memoria W^X: se escribe en una página `RW` y se pasa a `RX` con
  `mprotect`; nunca `RWX`. Si `mprotect` falla (SELinux, sistemas
  endurecidos), intérprete y un aviso con `-d`.

### 5. Cómo se activa

- `KINTSUGI_JIT=off|on|always` (por defecto `on`); `always` compila todo en
  la primera ejecución (para las pruebas).
- `vm.info()` dice si hay JIT y `vm.state()` cuántas funciones y bucles lleva
  compilados.
- **En el demonio**, desactivado hasta terminar la fase 3: el código
  generado amplía la superficie de ataque de un servicio con root cerca.
  Después se decide (ver "Decisiones abiertas").

## Fases

### Fase 0: medir y preparar (pequeña) — hecha

Hecho: preset `profile` (`KINTSUGI_PROFILE`, `kit/vm/src/engine/profile.c`),
`tests/rendimiento/perfil.sh`, programas nuevos `locales`, `campos` y `forin`,
y la prueba diferencial `tests/jit/run_diff.sh` (`jit_diferencial` en ctest).
Resultados arriba. Sin `perf` en el sistema; si se instala, sirve para mirar
dentro de cada opcode.

- Contadores por opcode en una compilación de perfil (`-DKINTSUGI_PROFILE`):
  cuántas veces y cuánto tiempo cada uno. Dicen qué plantillas hacen falta
  primero.
- Más programas en `tests/rendimiento/`: locales en una función, campos de
  objetos, `for-in` con locales.
- **Prueba diferencial** (`tests/jit/`): ejecuta cada `.pt` de
  `tests/lenguaje`, `tests/rendimiento` y `examples/language` con
  `KINTSUGI_JIT=off` y con `always` y compara las salidas. Vale desde la
  fase 1.

**Sale cuando:** el perfil está escrito en este documento y la prueba
diferencial existe (pasa trivialmente mientras no hay JIT).

### Fase 1: bytecode predecodificado (mediana) — hecha

Hecho (13/12/2026), con un cambio respecto a lo planeado: en vez de un
segundo intérprete sobre un arreglo `KInstr` (duplicar los 46 handlers), el
executor actual guarda la forma decodificada de cada instrucción caliente en
una tabla por posición del opcode (`BcStruct.fast`, `BcFast`). La semántica
sigue en un solo sitio y el JIT de la fase 2 puede leer la misma tabla.

- `PUSH_OBJ`: la constante y el pc siguiente.
- `LOAD_VAR`/`STORE_VAR` de un nombre: la celda de la variable
  (`BcVarCell`); la época del diccionario se compara por puntero
  (`epoch_at`, campo de `DcTable`/`DcTree`) sin llamar a DataCore.
- `x.k` (`LOAD_VAR` de dos pasos) y `o.k = v` (`SET_ITEM`): además, la celda
  del campo, válida mientras sea el mismo objeto y su época no cambie. Los
  objetos congelados no se cachean.
- Dos despachos: `dispatch_fast` solo mira `running`, el presupuesto y un
  límite precalculado; `dispatch_done` (tras `CALL`, `RETURN`,
  `DEF_FUNC`...) vuelve a leer el buffer y la profundidad.
- `push`/`pop` en línea; `JMP`/`JZ` sin `dcb_read`; enteros inmediatos sin
  `vm_math` en `ADD`, `SUB` y las comparaciones.
- Error encontrado por las pruebas: `true`, `false` y `null` no tienen bytes
  de operando, así que su casilla en la caché de operandos coincide con la
  posición de la instrucción siguiente. Por eso `BcFast` va en su propia
  tabla. Prueba: `tests/lenguaje/fast_paths.pt`.

Resultado (release, enchufado, `medir.sh 5`, ms de la VM; "antes" es con
todos los plugins abiertos al arrancar, como era):

| Programa | Antes | Después | Python | VM/Python |
|---|---|---|---|---|
| aritmetica | 386 | 176 | 162 | 1,1× |
| arreglos | 121 | 66 | 37 | 1,8× |
| bucle | 538 | 185 | 273 | 0,7× |
| cadenas | 58 | 34 | 34 | 1,0× |
| campos | 396 | 99 | 149 | 0,7× |
| forin | 76 | 36 | 32 | 1,1× |
| llamadas | 260 | 103 | 111 | 0,9× |
| locales | 321 | 131 | 126 | 1,0× |
| objetos | 174 | 119 | 62 | 1,9× |
| recursion | 107 | 43 | 33 | 1,3× |
| **Total** | **2437** | **992** | ~1019 | ~1,0× |

2,5 veces más rápido en total, más que la meta de la fase (1,3–1,6×). Lo
que queda lejos de Python es crear objetos y arreglos (DataCore) y llamar
(fase 4). En `locales` el despacho sigue siendo ~40 % del tiempo: es lo que
quita el JIT de la fase 2.

Lo planeado originalmente, como referencia:

- Al ejecutar por primera vez una función o un bloque, se traduce su
  bytecode a un arreglo de instrucciones de tamaño fijo (`KInstr`: opcode,
  operandos ya leídos, constantes como `KValue` con su referencia, celdas de
  variables y destinos de salto como índices). Archivo nuevo
  `kit/vm/src/engine/predecode.c`.
- Un intérprete de esa forma (`executor` sobre `KInstr`) que no lee el
  `DcBuffer`: `dispatch_done` queda en un decremento del presupuesto en los
  saltos hacia atrás y en las llamadas, no en cada instrucción.
- Cada **opcode pasa a ser una función** `static inline` (`vm_op_add(vm, ...)`)
  usada por los dos intérpretes, y después por el JIT. Así la semántica vive
  en un solo sitio.
- **Invalidación:** cada cuerpo lleva una versión que sube cuando la recarga
  en caliente lo cambia; la shell solo añade bloques nuevos.
- **Prioridades** (por la fase 0): `LOAD_VAR`/`STORE_VAR` con la celda y la
  ruta ya resueltas, despacho solo en saltos hacia atrás y llamadas, `CALL`.

**Sale cuando:** ASan y TSan pasan, la prueba diferencial pasa, y
`medir.sh` mejora (meta: 1,3–1,6× sobre hoy). Si no mejora, se entiende por
qué antes de seguir.

### Fase 2: JIT de base (grande)

- `kit/vm/src/jit/` (nuevo): con sljit, cada `KInstr` se traduce a una
  plantilla de código máquina.
- **Caminos rápidos dentro del código:**
  - `LOAD_LOCAL`, `STORE_LOCAL`, `PUSH` de constante, `POP`, `JMP`, `JZ`;
  - `ADD`/`SUB`/`MUL`/`LT`/`LTE`/`GT`/`GTE`/`EQ`/`NEQ` cuando los dos son
    enteros de 48 bits (comprobando que el resultado cabe; si no, al camino
    lento) o doubles;
  - `retain`/`release` en línea: si el valor no es un *handle* (mirando la
    etiqueta), no se llama a DataCore.
- **Todo lo demás** llama a la misma función de la fase 1 (`vm_op_*`).
- **Presupuesto:** un contador en un registro que baja en los saltos hacia
  atrás y en las llamadas; al acabarse, sale al intérprete con `vm->pc`, y el
  scheduler y los cortes de 5 s de los módulos siguen funcionando.
- **Errores:** cada llamada al camino lento devuelve si hubo error; si lo
  hubo, sale con `vm->pc` en esa instrucción (los mensajes son los de siempre).
- **Llamadas entre funciones compiladas:** en esta fase pasan por `OP_CALL`
  (crea el frame y salta al código compilado si lo hay).

**Sale cuando:** las dos suites y la diferencial pasan también con
`KINTSUGI_JIT=always` (nuevas pruebas `ctest` con esa variable), y `medir.sh`
llega a la meta (2–3× sobre hoy en bucle, aritmetica y llamadas).

### Fase 3: escalonado, OSR y caché (mediana)

- **Contadores:** cada función cuenta sus llamadas y cada salto hacia atrás
  sus vueltas, en la forma predecodificada. Al pasar un umbral (para
  empezar: 1000 vueltas o 100 llamadas) se compila.
- **OSR:** desde el intérprete, en la cabecera de un bucle caliente, se salta
  a su etiqueta en el código compilado.
- **Caché de código por `BcStruct`**, compartida entre las VM de ese
  bytecode, con un cerrojo al compilar. El código es reentrante: recibe la
  `VM*` como argumento y no guarda estado de ninguna VM.
- **Invalidación:** si la recarga en caliente cambia un cuerpo, su código se
  marca viejo y la siguiente entrada usa el intérprete hasta recompilar. El
  código viejo se libera cuando ninguna VM está dentro (contador de
  entradas).
- **Límite de memoria** de código (configurable); al pasarlo se dejan de
  compilar funciones nuevas.
- **Herramientas:** `/tmp/perf-PID.map` (perf ve los nombres de las
  funciones compiladas); `KINTSUGI_JIT_LOG=1` dice qué se compila y por qué
  no.

**Sale cuando:** las pruebas de recarga en caliente, shell, scheduler y
demonio pasan con el JIT, y un programa con 10 000 funciones no dispara la
memoria.

### Fase 4: optimizaciones (grande, por partes)

Cada una por separado, medida antes y después:

1. **Pila en registros** dentro de un bloque básico: `a + b` no escribe ni
   lee la pila; se vuelca solo antes de una salida o una llamada.
2. **Especialización por tipo con guardas:** si un local siempre fue entero,
   se compila como entero con una comprobación; si falla, sale al intérprete
   en esa instrucción (posible por la decisión 1).
3. **Doubles sin caja** en bucles numéricos.
4. **Cachés en línea** para `o.campo` (forma del objeto + posición) y para
   las globales (la celda ya existe: `BcVarCell`).
5. **Llamadas directas** entre funciones compiladas, sin pasar por `OP_CALL`,
   e **inlining** de funciones pequeñas.

**Meta:** el total de `medir.sh` por debajo de la mitad de Python.

## Pruebas

- Con cada fase, las suites ASan y TSan de siempre, y además las mismas con
  `KINTSUGI_JIT=always` (pruebas `ctest` nuevas, como `TramaScreen`).
- **Diferencial** intérprete/JIT (fase 0) sobre todos los `.pt` de pruebas y
  ejemplos.
- **Generador de programas aleatorios** (`tests/jit/fuzz.py`): expresiones,
  bucles, funciones y objetos válidos; cada uno con y sin JIT, comparando
  salidas. Se ejecuta en una prueba corta (cientos de programas con una
  semilla fija) y a mano en tandas largas.
- **Casos de borde** con prueba propia:
  - enteros en el límite de 48 bits, desborde a double, `NaN`, `-0`;
  - división por cero y errores en mitad de un bucle compilado (mensaje y
    línea iguales);
  - un módulo del demonio que no termina: el corte de 5 s sigue llegando;
  - recarga en caliente de una función mientras se ejecuta;
  - una función nativa que vuelve a entrar en la VM (`vm_call`, `trama.each`);
  - varias VM en varios hilos ejecutando el mismo código compilado (TSan).
- **Velocidad**: `medir.sh` en release antes y después de cada cambio del
  executor o del JIT (regla de `CLAUDE.md`), y las cifras en este documento.

## Riesgos

| Riesgo | Cómo se evita |
|---|---|
| El JIT da otro resultado que el intérprete | Una sola semántica (`vm_op_*`), prueba diferencial y fuzzer desde el principio |
| Fallos de memoria en código generado (ASan no lo ve) | Caminos rápidos pequeños; lo demás en C; `always` en las suites; plantillas probadas una a una |
| Carreras al compilar o liberar código | Caché con cerrojo, contador de entradas, TSan con `always` |
| Cuerpos cambiados en caliente | Versión por cuerpo; nunca se modifica código en uso |
| Seguridad (W^X, demonio) | Sin `RWX`; desactivado en el demonio hasta decidirlo |
| No mejora lo esperado | Cada fase tiene meta y medida; la fase 1 ya mejora sin JIT y el JIT es opcional |
| sljit no cubre algo | Llamar a C para eso; MIR como alternativa |
| Depender del formato KV64 de DataCore (otro repositorio) | Solo se usan sus macros públicas (`kvalue_kv64.h`); si cambian, una prueba del JIT lo detecta; con ID32, intérprete |

## Qué no cambia

El lenguaje, el formato `.kbc`, la API de plugins (`kintsugi_plugin_api.h`),
el demonio, Trama y las órdenes del cliente. Sin JIT (otra arquitectura, ID32,
`KINTSUGI_JIT=off`) todo funciona como hoy.

## Decisiones abiertas

- **Hecho: plugins al primer uso.** Al arrancar solo se leen del `.so` sus
  símbolos `kfn_` (sin `dlopen`); se abre cuando `LOAD_VAR` no encuentra un
  nombre que es uno de sus módulos (`plugin_autoload_module`). La VM arranca
  en 5 ms (antes 26 ms enchufado, 58 con batería).
- **Pendiente: el arranque de `kintsugictl`** (26 ms): enlaza SDL y FFmpeg
  directamente para abrir `.trama` sin la VM (145 bibliotecas). Abrir esa
  parte con `dlopen`, o pasar por el plugin `trama`, lo dejaría como la VM.
- **sljit o emisor propio** para x86-64 (recomendado sljit: varias
  arquitecturas por el mismo precio).
- **JIT en el demonio** tras la fase 3: activado (los módulos también ganan
  velocidad) o solo en la sesión del usuario.
- **Prioridad de aarch64** (Raspberry Pi, portátiles ARM).
- **Umbrales** de compilación: se ajustan con las medidas de la fase 3.

## Tamaño relativo

| Fase | Tamaño | Depende de |
|---|---|---|
| 0. Medir y preparar | Pequeña (hecha) | — |
| 1. Predecodificado | Mediana (hecha) | 0 |
| 2. JIT de base | Grande | 1 |
| 3. Escalonado, OSR, caché | Mediana | 2 |
| 4. Optimizaciones | Grande, por partes | 3 |
