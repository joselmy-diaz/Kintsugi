# Módulos VM: un script del demonio como servicio de otros

Un script instalado en el demonio queda en marcha con sus datos, y otros
scripts lo usan como módulo: **leen** sus variables y **llaman a sus
funciones**, que se ejecutan dentro de su VM. Los datos de un módulo solo
cambian a través de sus funciones: no hay ninguna forma de asignarlos desde
fuera. La fase 1 está implementada (ver "Fases").
Se apoya en el demonio ya implementado
([vm-demonio.md](vm-demonio.md)): socket, protocolo, tokens y polkit.

## Objetivo

Hoy `!# import "global.pz" in global` **copia** el código de `global.pz`
dentro del script que lo importa: cada script tiene su propia copia de
`tareas`, y lo que cambia uno no lo ve otro. Se quiere esto:

```js
// global.pz — instalado en el demonio: kintsugictl install global.pz
!# module
!# export tasks, add, toggle

var tasks = [
    {title: "Diseñar la pantalla de inicio", done: false},
    {title: "Publicar la versión 0.1", done: true}
];
var count = 2;

function add(title) {
    if (title == "") { return false; }
    tasks[count] = {title: title, done: false};   // un índice igual a la longitud añade al final
    count += 1;
    return true;
}

function toggle(i) { tasks[i].done = !tasks[i].done; }
```

```js
// tablero.pz — kintsugictl run tablero (instalado, con !# app) o kintsugictl tablero.pz
!# connect "./global.pz" in global

console.log(global.tasks);          // lee la variable en la VM de global.pz
global.add("Escribir la guía");     // la función corre dentro de global.pz
global.toggle(0);

var t = global.tasks;
t[0].done = true;                   // solo cambia la copia local, no el módulo
```

- `global.pz` corre **una sola vez**, en el demonio, y sus datos viven en su
  VM mientras el demonio esté en marcha.
- Cualquier script (tablero, otro script, la shell) ve los mismos datos: lo
  que cambia uno lo ven todos.
- `!# import` sigue copiando el código: cada programa tiene su copia. Las dos
  directivas se usan igual (`x.dato`, `x.f()`), con las mismas reglas: lo
  que se ve lo dice `!# export`, `x.dato` es el valor actual y `x.dato = v` es
  un error. Comparación y cuándo usar cada una:
  [lenguaje.md](../lenguaje.md#varios-archivos-include-import-y-connect).

## Cómo se ve en los scripts

### El módulo: `!# module` y `!# export`

- `!# module` marca un script instalado como módulo: cuando termina su código
  de nivel superior, **su VM no se libera**; queda en estado `serving`
  esperando llamadas. (Un script normal termina y su VM se libera, como hoy.)
- `!# export a, b, f` dice qué nombres de nivel superior se pueden usar desde
  fuera. Lo que no se exporta no se ve: el módulo decide qué es público.
  Variables exportadas: **solo se leen** desde fuera; funciones exportadas:
  se pueden llamar. Así el módulo es el único que decide cómo cambian sus
  datos (por ejemplo, `add` puede rechazar un título vacío).
- Un módulo sigue pudiendo usar todo lo demás (`daemon.*`, timers, waiters).

### Quien lo usa: `!# connect`

```js
!# connect "global" in global          // por nombre: el módulo ya instalado
!# connect "./global.pz" in global     // por archivo: se instala con el programa
global.tasks                           // valor actual (una copia)
global.add(a, b)                       // ejecuta add en el módulo y devuelve su resultado
```

- El módulo se usa como parte del lenguaje, sin funciones de llamada. Se
  resuelve al compilar (`Interpreter/src/modules/connect.c`): `global.tasks` pasa a
  `daemon._get("global", "tasks")` y `global.add(a, b)` a
  `daemon._call("global", "add", a, b)`. `_get` y `_call` son internas del
  plugin `daemon`: no se escriben a mano.
- `!# connect` declara el permiso `modules.use "global"`: no hace falta
  escribir `!# permission`.
- Con una ruta `.pz` (relativa al script), el nombre del módulo es el del
  archivo (`./lib/notes.pz` → `notes`) y `kintsugictl install` instala antes
  ese archivo como módulo (debe tener `!# module`). Todo se describe en los
  `.pz`: no hay que instalar los módulos aparte. Si el archivo falta, avisa y
  usa el módulo instalado con ese nombre.
- Errores al compilar: asignar `global.tasks = v` o dentro de él
  (`global.tasks[0].done = v`: los datos solo cambian con sus funciones),
  declarar una variable o función con ese nombre, usar `global` solo como
  valor, o dar el mismo nombre a un `!# import`. `{global: 1}` y `x.global` no se tocan.
- **Proyectos grandes: `project.pz`.** Un archivo `project.pz`
  en la carpeta del script o en una de arriba declara una vez
  los módulos y permisos de todo el proyecto:

  ```js
  // project.pz
  !# connect "./lib/global.pz" in global
  !# connect "sensors" in sensors
  !# permission state.read "home.*"
  ```

  Todo `.pz` de esa carpeta y sus subcarpetas tiene `global` y `sensors` y
  puede leer `home.*` sin declararlo. Se busca hacia arriba hasta la carpeta
  con `.git` o la carpeta personal (sin pasar de ellas). Solo admite
  `!# connect` y `!# permission`; con código da un error. Las rutas son
  relativas a `project.pz`. Un módulo del proyecto no se conecta a sí mismo,
  y `kintsugictl install` instala los módulos `.pz` del proyecto y muestra
  `Project: …/project.pz`.
- `daemon` queda para lo demás: `daemon.modules()` lista los módulos
  (`[{name, state, exports, calls}]`, sin pedir permisos; vacío sin demonio)
  y `daemon.module_exists("global")` dice si está instalado.

- Leer da una **copia** (los valores viajan como JSON): números, textos,
  bool, null, arreglos y objetos. Cambiar la copia guardada en una variable
  (`var t = global.tasks; t[0] = 1;`) es legal y solo
  cambia la copia. Una función no se puede pasar ni devolver (llega como
  `null` y se avisa en el registro).
- Si el módulo no exporta ese nombre, o una función falla, la operación da
  su error en la línea del script:
  `the module "global" does not export "secret"`.
- Si el módulo no está cargado:
  - **Sin instalar** (`kintsugictl x.pz`, el demonio en marcha): es un error
    antes de pedir los permisos, que dice cómo instalarlo o arrancarlo
    (`comprobar_modulos_conectados` en `kit/vm/src/demonio/ejecucion.c`).
  - **Sin demonio**: el script corre con un aviso y cada acceso da `null`
    (como `daemon.*`).
  - **Instalado en el demonio**: se avisa una sola vez en su registro y cada
    acceso da `null`; los scripts arrancan en cualquier orden.

**Antes** (fase 1) se usaban `daemon.module_get("global", "tasks")` y
`daemon.module_call("global", "add", a)`; se quitaron en favor de
`!# connect`, que integra el módulo en el lenguaje.

## Cómo funciona en el demonio

### Ciclo de un módulo

1. `kintsugictl install global.pz` (como cualquier script). El token no
   cambia: el demonio lee `!# module` y `!# export` del `.pz` al cargarlo,
   después de comprobar su sha256 con el token (así también están firmados).
2. El demonio lo carga y ejecuta su código de nivel superior (`running`).
3. Al terminar, si es módulo, pasa a `serving`: la VM sigue en memoria con
   sus globales, fuera del scheduler.
4. Cada llamada se ejecuta en esa VM **de una en una** (como un actor): no
   hay dos funciones del módulo corriendo a la vez, así que el módulo no
   necesita cerrojos.
5. Si una función falla, la llamada devuelve el error y el módulo sigue
   sirviendo (no se reinicia por un error en una llamada). Si falla su
   código de nivel superior, se reinicia como los demás scripts (1, 2, 4 s).
6. `reload global` y reiniciar el demonio ejecutan otra vez su código y
   después sus **datos guardados** (ver abajo), así que no los pierde.
   `stop` lo detiene: las llamadas responden `not_running`. `remove` borra
   también sus datos guardados.

### Datos guardados (`state/modules/NOMBRE.kbc`)

Los datos de un módulo se guardan en un archivo con la forma de un `.kbc`:
`KINT`, un número de versión, una cabecera y, por cada variable exportada que
no es función, `OP_PUSH_OBJ valor` y `OP_STORE_VAR nombre`. Se escribe (de
forma atómica) después de cada llamada que cambia los datos (se compara su
JSON antes y después).

Al arrancar, cuando el código del módulo termina, se lee ese archivo
(`leer_datos`, en `demonio/modulos.c`) y se ponen sus variables; después el
módulo empieza a servir. No se ejecuta y **no se mira su versión**: esos dos
opcodes y la forma de los valores no cambian nunca, así que subir
`BYTECODE_VERSION` no deja a ningún módulo sin sus datos. Si el archivo está
dañado, se aparta como `NOMBRE.kbc.corrupt-FECHA`.

El `.kbc` firmado de `scripts/` sí es de una versión de bytecode. Con otra, el
script queda en error («install the script again») y sus datos no se tocan: se
recuperan al instalarlo otra vez (`kintsugictl install`). `remove` los borra,
así que no hay que quitarlo antes.

### Ejecutar las llamadas

- Cada módulo tiene una **cola de llamadas** y un **hilo propio** que la
  atiende: saca una petición, la ejecuta (un bucle como el de `vm_call`, de
  `core.c`, que además mira el tiempo cada 1024 instrucciones) o lee en
  `vm->globals`, y responde. Las funciones se buscan en `root`, donde las
  registra `OP_DEF_FUNC`. Desde fuera nunca se escribe en
  `vm->globals`: solo el código del propio módulo lo cambia. Así una función lenta del módulo no bloquea el
  hilo del demonio ni a los demás módulos.
- Límites por llamada: tiempo máximo (5 s por defecto; al pasarse se
  interrumpe la VM y la llamada devuelve `timeout`), tamaño de los argumentos
  y del resultado (64 KB, como los valores del estado global) y llamadas en
  cola por módulo (256; al pasarse, `busy`).
- Fase 1: mientras sirve, el módulo **no** atiende timers ni waiters
  propios (si una función inicia uno, se avisa en su registro). Más
  adelante el hilo del módulo procesará sus callbacks en la misma cola,
  para que nunca corran a la vez que una llamada.

### Versión y cambios

Cada variable exportada lleva una **versión** que sube cuando cambia (cuando
una llamada o un callback del módulo la deja distinta; se compara su JSON
antes y después). Con eso:

- `daemon.module_wait("global", "tasks", segundos)` espera a que cambie, como
  `daemon.wait` con el estado global.
- Una vista de Trama que lee `global.tasks` se **actualiza sola** cuando otro
  script la cambia: el plugin se suscribe a las variables del módulo que leyó
  la vista y, al cambiar alguna, la vuelve a construir (como `trama.watch`).

### Protocolo (nuevas peticiones)

| Petición | Respuesta |
|---|---|
| `module_get NAME VAR` | `{"ok":true,"value":...,"version":N}` |
| `module_call NAME FUNC JSON_ARGS` | `{"ok":true,"value":...}` o `{"ok":false,"code":"error","error":"..."}` |
| `module_wait NAME VAR VERSION SECONDS` | Cuando la variable pasa de esa versión, o `null` al agotar el tiempo |
| `modules` | Módulos en marcha, sus exportados y cuántas llamadas atendieron |

`module_get` lo puede pedir un programa con `modules.use` para ese módulo
o una conexión que ya pasó la autorización de ver (`status`, `logs`...;
root siempre): así la extensión de VS Code muestra los datos sin ser un
script. `module_call` siempre necesita `modules.use`.

No hay petición para asignar: el protocolo no deja cambiar los datos de un
módulo salvo llamando a sus funciones. Códigos nuevos: `not_found` (no está
instalado), `not_module`, `not_running`, `not_exported`, `not_function`,
`not_variable`, `timeout`, `busy`, `limit`. En la fase 1 `module_get` aún no
devuelve `version`. En los scripts, `module_get` y `module_call` salen de
`!# connect` (`daemon._get` / `daemon._call`) y `modules` de `daemon.modules()`. Un script instalado en el mismo demonio no pasa por el socket: el
plugin pone la petición directamente en la cola del módulo.

## Permisos

Un permiso nuevo, con el nombre del módulo como alcance:

| Permiso | Qué permite | Alcance |
|---|---|---|
| `modules.use` | Leer y llamar a lo que exporta un módulo | Nombre del módulo, o `"*"` |

- Lo declara `!# connect "global" in global` (o, a mano,
  `!# permission modules.use "global"`).
- Instalados: va en su token, como los demás. Sin instalar: se pide con
  polkit para esa ejecución (acción `org.kintsugi.temporary`, `auth_self`).
- `!# export ... for users` no es del demonio, que no tiene cuentas: es de los módulos que
  atienden a un navegador (`docs/web.md`). Con él, el demonio no instala ni carga el módulo.
- Las funciones del módulo corren **con los permisos del módulo**, no con los
  de quien llama: si `global.pz` puede escribir `home.*`, `global.add` puede
  hacerlo aunque `tablero.pz` no tenga ese permiso. Por eso solo se exporta lo
  que se quiere ofrecer.

## En la terminal

```
● kintsugi  running · 12 min · PID 4821 · 2 scripts · 0 keys

  SCRIPT      STATE           UPTIME      RESTARTS    CPU
  global      ◆ serving       12 min      0           40 ms
  sensors     ◐ waiting       12 min      0           80 ms
```

- `serving` con su símbolo (`◆`, cian).
- `kintsugictl status --json`: de cada módulo, sus exportados (`exports`) y las
  llamadas atendidas (`calls`).
- `kintsugictl permissions` muestra `modules.use global` como los demás.
- Al ejecutar un script que conecta un módulo por ruta (`!# connect
  "./global.pz"`), el cliente compara el sha256 del `.pz` del proyecto con el
  instalado (`modules` da `sha256`) y, si no coinciden, avisa que el demonio
  sigue con el viejo y cómo actualizarlo (`kintsugictl install SCRIPT.pz`).
- Tras cada `g.f(...)` que responde bien, la VM marca su estado como cambiado
  (`vm_state_changed`): Trama vuelve a dibujar la vista con los datos nuevos
  aunque no cambie ninguna variable del script.

## Dónde está cada cosa

| Pieza | Archivos |
|---|---|
| `!# module` y `!# export` al compilar | `Interpreter/src/Preprocessor.c` |
| Leer `!# module` y `!# export` del `.pz` verificado | `kit/vm/src/directives.c` (`kdirectives_read`), desde `verificar` en `scripts.c` |
| Permiso `modules.use` | `kit/vm/src/demonio/token.c` (`PERMISOS`) |
| Estado `serving`, cola, hilo, versiones | `kit/vm/src/demonio/modulos.c`, `scripts.c` |
| Peticiones `module_*` y `modules` | `kit/vm/src/demonio/ordenes.c` (su permiso, en la tabla de `protocolo.c`) |
| `!# connect` (reescribe los usos, declara el permiso) | `Interpreter/src/modules/connect.c` |
| Instalar los `.pz` conectados con el programa | `ctl/daemon.pz` (`install_file`) |
| `daemon._get/_call`, `daemon.modules/module_exists` | `kit/vm/plugins/daemon.c` |
| Vista que se actualiza con el módulo | `Trama/bindings/kintsugi/src/tk_watch.c` |
| Los módulos en `kintsugictl status`, símbolo de `serving` | `ctl/daemon.pz` |
| Colores y autocompletado | la extensión de VS Code (otro proyecto) |

## Fases

1. **Módulo que sirve** (hecha): `!# module`, `!# export`, estado
   `serving`, cola e hilo, `module_get/call` y `modules` por el protocolo,
   `modules.use`, datos guardados como `.kbc`,
   `!# connect "módulo" in nombre` (`nombre.variable`, `nombre.funcion(...)`;
   con una ruta `.pz` se instala junto al programa), `daemon.modules()` y
   `daemon.module_exists(nombre)`. Si el módulo no está
   cargado se avisa **una vez** (`⚠️  The module "x" was not loaded...`) y
   todo lo que se le pide da `null`.
2. **Cambios en vivo**: versiones, `module_wait` y vistas de Trama que se
   actualizan solas.
3. Terminal (`modules`, `serving`), editor y ejemplo: `Trama/examples/interfaces/`
   con `global.pz` como módulo y `tablero.pz` y otro script usándolo a la vez.

## Pruebas (`tests/demonio/`, con `--data` y `--test-permissions`)

- Un módulo instalado queda en `serving` y conserva sus datos entre llamadas.
- Dos scripts sin instalar conectados al mismo módulo ven los cambios del otro.
- Un módulo que no está: sin instalar es un error (`lost.pz`); instalado, un
  aviso y `null`.
- Lo no exportado no se ve; sin `modules.use` se niega; una función que
  falla devuelve el error y el módulo sigue sirviendo.
- Una llamada que no termina se corta a los 5 s y el módulo sigue.
- `module_wait` despierta cuando otro script llama a una función que cambia
  la variable.
- `reload` y reiniciar el demonio conservan los datos guardados; `stop` hace que las llamadas den
  `not_running`.
- ASan y TSan (la cola y el hilo de cada módulo son el punto delicado).

El ejemplo `Trama/examples/interfaces/board.pz` usa la API de la fase 1
con `!# connect "./global.pz" in global`: `kintsugictl install tablero.pz`
instala también `global.pz` como el módulo `global`. `tablero.pz` lleva
`!# app`: el demonio no lo arranca y se abre con `kintsugictl run tablero`
(ver "Apps" en `vm-demonio.md`).

## Decisiones tomadas

- Los datos de un módulo se guardan en el disco y se recuperan al arrancar
  (ver "Datos guardados").
- Si el módulo no está cargado: en el demonio y sin demonio, un aviso una
  sola vez y `null` en cada acceso (el script sigue); un script sin
  instalar, con el demonio en marcha, no arranca y dice cómo instalarlo.
- Con `!# connect`: el módulo es parte del lenguaje; `daemon.module_get` y
  `daemon.module_call` ya no existen.

## Problema conocido

- `OP_DEF_FUNC` registra las funciones en `root`, que comparten todas las
  VM del proceso. En el demonio, dos scripts con una función del mismo
  nombre se pisan (y la función apunta al bytecode de uno de ellos). Afecta
  también a las funciones exportadas de un módulo. Hay que pasar las
  funciones a las globales de cada VM (toca el executor: medir antes y
  después).

## Decisiones abiertas

- ¿Llamadas en paralelo a un mismo módulo si sus funciones solo leen, o
  siempre de una en una (propuesto: de una en una, es más simple y seguro)?
- El demonio corre como `kintsugi`, sin sesión gráfica: un módulo no puede
  abrir ventanas; las ventanas las abre quien lo usa (tablero.pz).
