# Notas internas

Cómo funciona cada parte por dentro, agrupado por área. `CLAUDE.md` dice
dónde está cada cosa; aquí está el detalle que hace falta al cambiarla.
«Trama/», «Guía/» y los demás proyectos, como en `CLAUDE.md`.

## Compilador y bytecode (`Interpreter/`, `kit/vm/src/bytecode.c`)

- Al cambiar la gramática (`piece.y`, `tokens.yinc`, `markup.yinc`), el
  parser se regenera en la compilación. En ella solo hay llamadas: lo que emiten está en
  `Interpreter/src/compiler/` (la lista de archivos, en `Interpreter/README.md`).
- **Estado al compilar**: `Compiler` (`compiler.h`) lo lleva todo. El único que hay es de
  `compiler.c` (`parserManage`), y las demás funciones lo reciben (`c`; la gramática, con
  `%extra_argument`). Cada archivo suelta lo suyo en su `..._reset`; entre una compilación y la
  siguiente (la shell) solo quedan `all_named`, `function_base` y `known`. Lo que se pregunta después
  de compilar está aparte: `ProgramInfo` (`modules/info.c`: connects, `project.pz`, archivos leídos) y
  `g_declared` (`Preprocessor.c`: permisos, `!# module`, `!# app`). Se compila un programa cada vez y en
  un solo hilo: nada de esto es `_Thread_local`.
- **Funciones** (tabla, desde v7): si hay funciones, el código empieza con `OP_FUNCTIONS`
  (tabla: posición relativa, parámetros y nombre solo si lo lleva), sigue el
  código principal, un `JMP` y los cuerpos, uno detrás de otro
  (`piece_prescan`, en `compiler/prescan.c`, y `piece_link`, en `compiler/link.c`). La cabecera lleva `functions` (cuántas) y `exports`.
  Un cuerpo puede apuntar a operandos del principal o de funciones
  anteriores (`BcCrossRef`, distancia de 4 bytes escrita al enlazar).
- Llevan nombre (y quedan en las globales) las exportadas, las que comparten
  nombre con una variable, las de `onClick="f"` y, en la shell, todas; las
  demás se cargan con `LOAD_FN n`. Si un programa llama a `trama.load`/
  `components` o a `trama.window("...")`, `piece_prescan` deja todas con
  nombre.
- **Condiciones**: `!x` delante de un `JZ` (`if`, `while`, `for`, `? :`) es un `JNZ`, sin `NOT`. Un `&&` o un `||` que acaba
  en un salto así no deja su valor en la pila: `JZ_KEEP` pasa a `JZ` y `JNZ_KEEP` a `JNZ`, directos a donde toque
  (`threadLogic`, en `compiler/loops.c`). Los campos sin parchear van encadenados; `patchJump` los sigue. Quitar o cambiar lo
  último escrito solo vale si ningún salto llega ahí (`endsWith`). Prueba: `tests/lenguaje/conditions.pz`.
- **`a ** b`** es `OP_POW`: da lo mismo que `math.pow`, sin buscar `math` (lo que no es un número cuenta como 0).
- **Saltos y operandos** (`kit/vm/include/bytecode.h`): saltos de 32 bits (`bc_jump_t`,
  `BC_JUMP_SIZE`) y operandos repetidos como referencia hacia atrás
  (`BC_OPERAND_REF` + distancia; `bcEmitOperand`). Todo es relativo: la
  shell añade bytecode al final sin cambiarlo.
- **Líneas** (solo en memoria, nunca en el `.kbc`): al compilar un `.pz`
  para ejecutarlo, cada token lleva línea y archivo, `bcSetPosition` +
  `bcMark` apuntan dónde cambia la línea y `piece_build_debug` arma el
  `BcDebug` (`pc → línea`, archivos, nombres de funciones y de sus locales).
  `parserTakeDebug` → `vm_runner_execute` → `vm->bytecode->debug`; los
  errores del executor usan `VM_ERROR`/`vm_where` (`app.pz:12:`).
- **Versión**: hay una sola, `BYTECODE_VERSION` (`bytecode.h`): se escribe y se
  lee esa, y un `.kbc` de otra no se carga (dice que hay que compilar el `.pz`
  otra vez). Al cargar un `.kbc`, `verify.c` mira que todo él sea válido. Las
  dos cosas las prueba `BytecodeVerificado`. Los datos de los módulos del
  demonio no dependen de ella (`modulos-vm.md`, «Datos guardados»); los scripts
  y apps instalados sí: al subirla hay que instalarlos otra vez.
- **Locales**: dentro de una función, parámetros, `var`/`let`/`const`,
  variables de `for-in` y campos de props son locales por posición: el
  cuerpo empieza con `OP_ENTER n` (obligatorio) y se usan con `LOAD_LOCAL`/`STORE_LOCAL`/
  `FOR_LOCAL` (`vm->locals`). Antes de declararse, un nombre va por nombre.
- **Flechas** (`x => ...`, `(a, b) => {...}`), `function (x) {...}` y
  `c ? a : b`: `piece_mark_arrows` marca el `(`, el parámetro solo y el `{`
  de cada `=>` (ARROW_OPEN/ARROW_PARAM/ARROW_BODY) antes de parsear; cada
  `=>` y `function (` cuenta como función en `piece_prescan` (sin nombre: se
  cargan con `LOAD_FN`, con la base `parserFunctionBase` en la shell).
- **Closures**: dentro de otra función, un nombre que es local de una de
  fuera se captura en una local nueva (`resolveName`); al crearla,
  `OP_CLOSURE idx n slots` hace `{__call: función, __env: [slot, valor...]}`
  y `vm_enter_user_function` copia los valores en esas locales. La que cambia
  después de capturarse no se guarda directamente sino en una caja, un arreglo de un
  elemento (`isBoxed`, `emitNewBox`): se copia la caja y todos ven el mismo valor; en un
  bucle, cada vuelta tiene la suya. Una
  `function g` anidada se guarda en la local `g` de la de fuera y se llama a
  sí misma con `OP_LOAD_CALLEE`. `vm_is_callable` acepta closures.
  Pruebas: `tests/lenguaje/closures.pz`, `closures_shared.pz`.
- **`Sugar.c`** traduce, token a token y antes de compilar, `{a}`, desestructurar, `?.` y los
  cuerpos sin llaves, y marca `switch`/`case`, que no son palabras reservadas.
- **Errores**: `try`/`catch`/`throw` (`OP_TRY`, `OP_END_TRY`, `OP_THROW`) y desde dónde se
  llamó, en `kit/vm/src/engine/errors.c`. Prueba: `tests/lenguaje/errors_try.pz`.
- **Métodos**: `o.f(args)` compila a `OP_CALL_METHOD f argc`: arreglos,
  textos y números usan sus métodos (`map`, `filter`, `split`, `toFixed`...,
  `vm_builtin_method` en `kit/vm/src/engine/methods.c`); los objetos, su
  campo. Se encadena tras una llamada, un índice, un literal o `(expr)`
  (`stack_value` en `piece.y`). Prueba: `tests/lenguaje/methods.pz`.
- `x += v` (y `-=`, `*=`, `/=`, `%=`) vale para nombres, `a[i]` y `o.k`: el
  índice se evalúa una vez (`OP_DUP2` + `GET_INDEX`, que también lee
  `o["k"]`). Con un módulo de `!# connect`, `g.x += v` es un error.
- `a[i] = v` y `o.campo = v` cambian en su sitio (`OP_SET_ITEM`); un índice
  igual a la longitud añade al final. `a.length`/`s.length` los da
  `vm_path_step` (`values.c`).

## Include, import y connect (`Interpreter/src/modules/`)

- `!# include "f.pz"` e `!# import "f.pz" in nombre` se expanden sobre los
  tokens antes de parsear. `import` renombra los nombres de nivel superior a
  `$N$nombre` y reescribe `nombre.x` a `$N$x` (`rewrite_imports`: siempre el
  valor actual). Solo se ve lo de su `!# export` (si tiene); `nombre.x = v`
  (o `nombre.x[i] = v`) es error; `nombre` solo es el objeto con lo
  exportado. Importar un archivo con `!# module` avisa (es una copia); sus
  `!# module/export/app` no pasan al programa. Rutas relativas al archivo;
  cada archivo se carga una vez. Si falta, avisa y sigue (`import` deja un
  objeto vacío). Pruebas: `tests/lenguaje/import_live.pz`,
  `tests/import/run_import.sh`.
- `!# connect "global" in g` (o `"./global.pz"`): `g.x` y `g.f(...)` se
  reescriben a `daemon._get/_call`, con el permiso `modules.use` implícito;
  `g.x = v` es error. Con una ruta `.pz`, `kintsugictl install` instala antes
  ese módulo. Módulo que no está: un script sin instalar con el demonio en
  marcha da un error antes de pedir permisos (`comprobar_modulos_conectados`,
  `kit/vm/src/demonio/ejecucion.c`); sin demonio o en el demonio, aviso
  y null.
- `!# connect "./notes.pz"` de un módulo de la app (`is_own_module`: permiso `files...` o `computer`, o un `for`): en
  una ventana va dentro (`add_served` crea sus carpetas y pone los `for users`); con `KINTSUGI_PLACE`, se llama por
  la red. `check_wait` no deja llamarlo donde no se puede esperar. Cómo se reparte:
  - **Compilador** (`Interpreter/src/modules/`): `modules_export_audience` lee el `for`. En una ventana el módulo va
    dentro del programa y `add_served` hace lo que haría `kintsugictl module`: crea las carpetas de `files.write` y
    pone delante de cada función `for users` otra (`NOMBRE__users`) que mira si alguien ha entrado. `check_wait` es
    el error de llamar donde no se puede esperar, y `Ranges`, lo que hace que cada archivo tenga sus nombres.
  - **`kintsugictl module serve`** (`ctl/module.pz`, `ctl/src/confine.c`): el proceso de fuera no tiene límites y está
    entre el servidor y el módulo. Sabe de quién es la sesión, guarda las cuentas (`lib/accounts/store.pz`) y se
    lo dice al de dentro, que solo ve sus carpetas y ejecuta `lib/module_calls.pz` y `lib/accounts/served.pz`. El formato
    de las líneas, al principio de `ctl/module.pz`.
  - **`accounts`** en un módulo servido es `accounts/served`: `modules/files.c` elige `NOMBRE/served` si existe.
  - **Servidor** (`host/src/modules.c`, `serve/lib/modules.pz`): pone la cookie `kintsugi-user-PUERTO` y no mira las
    cuentas. `modules_unsafe` es por qué un sitio público no arranca.
  - **VM web** (`ScriptError` en `vm/src/values.js`): la promesa de una espera que falla con él lanza el error donde
    el programa esperaba.
  - **El demonio** no tiene cuentas: no instala ni carga un módulo con `for` o con `accounts`.
- `project.pz`, en la carpeta del script o en las de
  arriba (hasta la que tiene `.git` o la personal): `!# connect` y
  `!# permission` valen para todos los `.pz` del proyecto; lo demás que admite, en
  `docs/proyecto.md`.

- **Biblioteca de Kintsugi** (`lib/`, `!# import "time"`): `Interpreter/cmake_embed_lib.cmake`
  convierte `lib/**/*.pz` en `generated/kintsugi_lib.c`
  (`kintsugi_lib.h`). En `modules/files.c`, `resolve_path`/`load_tokens`
  atienden los nombres solos (sin `.pz` ni `./`, `is_kintsugi_name`) antes
  del disco; por dentro su ruta es `kintsugi:time` (`KINTSUGI_LIB` los cambia por una
  carpeta). Como `import` inserta tokens al compilar, el módulo queda
  dentro del bytecode del programa.
- **Plugins que hay que importar**: `plugin_pass` (`modules/plugins.c`), al
  principio de `expand_into`, en cada archivo: quita los
  `!# import "fs"`, reescribe su alias (`files.x` → `fs.x`, más
  `var files = fs;`) y da error si un `fs.x` (o ffi, vm, daemon...) no está importado ni declarado en ese archivo. La lista es
  `PLUGIN_MODULES`, más los plugins instalados; `console` y `math` están pero no hacen falta. La shell
  lo apaga con `modules_set_shell(true)`. En la VM no cambia nada (siguen
  abriéndose al primer uso, `plugin_autoload_module`).

## Executor (`kit/vm/src/engine/executor.c`)

- Computed goto. Cada instrucción caliente guarda su forma decodificada en
  `BcStruct.fast` (`BcFast`, por posición del opcode; aparte de `operands`,
  porque `true/false/null` no tienen bytes de operando).
- `LOAD_VAR`/`STORE_VAR`/`DECL_VAR` guardan la celda de la variable y
  `x.k`/`o.k = v` la del campo (`BcVarCell`, válida mientras el diccionario
  sea el mismo y su `epoch` no cambie).
- **Código máquina** (`kit/vm/src/jit/`): se compila un bucle a las 32 vueltas y una función a las 100 llamadas
  (`vm_jit_function`, con la cuenta en la casilla de su `OP_ENTER`). `vm_jit_run` va de un código a otro sin volver al
  intérprete; lo usan `execute_run` y `vm_call` (un `map`). Quien ejecute código por su cuenta tiene que mirar después
  `has_error` y llamar a `vm_error_catch`, como `vm_execute_run`: si no, se pierde un `throw`.
- **Objetos con los mismos campos** (`{x: 1, y: 2}` en un bucle): `MAKE_OBJECT` guarda su forma en el bytecode (`BcShape`)
  y crea el objeto con los campos ya ordenados (`dc_tree_of_shape`). Los textos de menos de 24 bytes y los arreglos de
  hasta 4 valores van dentro del objeto (`small` en `DcString` y `DcArray`): nunca hacer `free` de `chars` ni de `items`.
- Qué va dónde: `executor.c`, el bucle con lo frecuente de cada instrucción;
  `slow_paths.c`, lo demás, fuera de línea (errores, tipos mezclados, una
  variable que aún no está en su casilla, crear arreglos y objetos, `f(...x)`,
  las esperas); `executor_internal.h`, lo que va en línea y comparten los dos y
  el JIT (la pila, las casillas, `vm_numbers` = cuentas y comparaciones de
  números inmediatos). Las funciones de `slow_paths.c` que devuelven `bool` dan
  `false` si el bytecode está mal (`op_error`). Meter algo en el bucle lo hace
  más lento aunque no se ejecute: medir con `ciclos.sh` (y `KINTSUGI_JIT=off`,
  o casi todo lo hace el JIT).
- Ciclos de objetos: `dc_collect` (`collect.h` de DataCore, [ciclos.md](ciclos.md)). Está apagado en cada heap
  hasta `vm_collect_enable`, que solo llama quien ejecuta un programa en su hilo (el cliente y `kintsugiVm`),
  nunca el demonio. Se mira cada 65 536 instrucciones, en las funciones largas que llama un `map` y al
  volver de las que llama un plugin. `KINTSUGI_COLLECT_EVERY=100` lo fuerza cada 100 objetos.
- El resto de `engine/`: `core.c` (crear y destruir la VM, la pila, llamadas y
  tareas), `values.c` (igualdad, verdad, texto, campos y closures: solo depende
  de DataCore), `root.c` (`root` y su candado), `vm_log.c` (`vm_where` y los
  mensajes con su sitio), `errors.c`, `math.c` y `methods.c`.
- Dos despachos: `dispatch_fast` (instrucciones que no ejecutan código
  nativo ni cambian de marco) y `dispatch_done` (`CALL`, `RETURN`...).
  Prueba: `tests/lenguaje/fast_paths.pz`.
- Objeto llamable: un objeto con `__call` (función nativa) se llama como una
  función y recibe el objeto como `self` (`vm_call_native`, en `core.c`: la
  usan `OP_CALL` y `vm_call`).
- Números: se imprimen con `kv_number_text`
  (`kit/vm/src/utils/string_utils.c`), sin notación científica; los enteros,
  exactos (`vm_concat_text`), sin pasar por double.
  `7 / 4 == 1.75`, `8 / 4 == 2`; `%` con decimales usa `fmod`.

- **Depurador**: con `vm->debug` (`VmDebug`), `vm_execute_run` usa `debug_run`: instrucción a instrucción, sin JIT, y llama a
  `place` donde lo pide `watch`. Lo demás está en `ctl/src/debugger.c`: marca en un byte por `pc` dónde empieza cada línea y
  dónde hay un punto de parada; parado es no volver de `place`. Una función empieza detrás de su `OP_ENTER`/`OP_REST`, que no
  se ejecutan (`entry_pc`). En `BcDebugFunction.locals`, `&x` es una local en su caja. Prueba: `Debugger`. Lo que se dicen él y el
  editor: `docs/vm/DEBUG.md`; si cambia, también `src/debug.pz` de partinIde.

## Plugins (`kit/vm/plugins/`, `kit/vm/src/plugin_autoload.c` y `plugin_symbols.c`)

- Funciones `kfn_` en `.so`. Se abren al primer uso
  (`plugin_autoload_module`, desde `LOAD_VAR` cuando un nombre no está en
  ningún ámbito): al arrancar solo se leen sus símbolos. `main` se abre
  siempre; `vm.modules()` los abre todos. Todo, en `docs/vm/PLUGIN_AUTOLOAD_GUIDE.md`.
- `kintsugi_vm_api.h` expone información, módulos y estado de la VM; el
  plugin `vm` lo da a los scripts (`docs/vm/VM_API.md`).
- `vm.run(código, {timeout, window, dir})`: otro `kintsugictl` con un
  archivo temporal (grupo propio), salida por una tubería que
  vigila el servicio de esperas; da `{ok, output, code, timed_out}`. Sin
  `window`: `SDL_VIDEODRIVER=dummy` y `TRAMA_FRAMES=2`.
- `ffi` (`ffi.c`, libffi, `docs/vm/FFI.md`): solo si hay libffi
  (`plugins/libkffi.so`); no vale en el demonio. Prueba: `tests/ffi/`.
- `parallel` (`parallel.c`, `docs/vm/PARALLEL.md`): repartir cálculo entre hilos.
- `fs` (`fs.c` y `fs_manage.c`, `docs/vm/FS.md`): rutas relativas al
  script (`kvm_script_path`); no vale en el demonio. Pruebas: `tests/fs/`.
- `math` (`sin`, `cos`, `sqrt`, `pow`, `min`, `max`, `random`...). `now()`
  (plugin `main`) da segundos de `CLOCK_MONOTONIC`, el mismo reloj en todos
  los procesos.

## Esperas (`kit/vm/src/waiter.c`, guía `docs/waiters.md`)

- `await x` (`OP_AWAIT`) da el resultado de un waiter cuando termina (otro
  valor, igual). Un solo servicio por proceso (`poll` con plazos,
  descriptores y `eventfd`; sin sondeo activo).
- En el scheduler la VM se suspende (`vm->awaiting`, `VM_STEP_WAITING`) y el
  servicio la despierta (`waiter_set_done_hook`); en `vm_run` y en llamadas
  anidadas, `waiter_wait`. Al terminar el script se cancelan sus esperas
  (`waiter_cancel_owner`).
- Esperas automáticas (`WaiterSpec.auto_await`, como `daemon.wait`): dan el
  valor sin `await` y también suspenden la VM (`vm->await_call`).
- Eventos de Trama: tareas (`vm_call_task`/`vm_task_resume`,
  `tk_events_resume`): un `await` en un `onclick` no congela la ventana.
- Plugin `main`: `wait`, `check`, `result`, `cancel`, `open_file`.
  `exit(code)` (`kvm_exit`): `vm->exit_requested` para la VM; `run_nested`
  no la vuelve a arrancar y `vm_call`/`vm_task_resume` no ejecutan nada más;
  `vm_step` da HALTED sin esperar waiters; `vm_runner_execute` devuelve el
  código y Trama cierra la ventana (`TRAMA_DOCUMENT_CLOSE` en `view_update`).
  `args()`: `kvm_set_script_args` (lo de detrás de `--`). Pruebas: `test_waiter`, `tests/lenguaje/waiters.pz`
  y `tests/demonio/run.sh`.

## Demonio, módulos y apps

- Diseño: `vm-demonio.md`, `modulos-vm.md`, `modulos-posiciones.md`.
- `kintsugid` (`kit/vm/src/demonio/main.c`): socket, estado global, polkit.
  El protocolo va en capas: `conexiones.c` (el socket) → `protocolo.c` (parte
  la línea una vez, la busca en `ORDENES` y decide si pasa) → `ordenes.c`,
  `procesos.c`, `remotas.c`, `emparejar.c` (la ejecutan) → `respuestas.c`.
  En `libkintsugi_vm` solo quedan rutas, tokens, el cliente del socket y el
  puente `puente.c` (lo llama el plugin `daemon`;
  `kintsugid` registra sus funciones con `kdemonio_registrar`; en otro
  proceso no hay nada).
  Un script instalado con una directiva `!#` que no existe no se carga
  (estado `invalid_token`): sin entenderla no se sabe si es una app o un módulo.
  Las directivas las lee un solo sitio, `kit/vm/src/directives.c` (demonio,
  `kintsugictl run`, `admin.directives`; el compilador le pregunta cuáles hay).
  Se leen del `.pz` y no del `.kbc`: el token firma los dos, pero el `.kbc` lo
  compila quien instala, sin root, y nadie comprueba que salga de ese `.pz`; lo
  que se puede leer es el `.pz`. Al instalar se compara con lo que entendió el
  compilador y, si no coincide (`x(); !# app`), no se instala. Sus datos se quedan hasta que se reinstala.
  `kit/vm/src/instalador.c` es el ayudante con root (`kintsugi-installer`): lleva
  dentro solo rutas, tokens, firma y JSON, no la biblioteca de la VM.
- Otros equipos: `emparejar.c` da un token remoto con un código de un solo uso
  (`pair-open`, `pair`), `peticiones.c` hace que lo enseñe un módulo cuando otro lo pide (`pair-offer`, `pair-request`) y `pasarela.c` lee `gateway.conf`. El servicio lo prepara
  `instalador_pasarela.c`, con root; quien se lo pide es la orden `gateway`, que la pone la pasarela al instalarse. Ver
  `vm-demonio.md`, «Otros equipos».
- Qué puede cada equipo: `access.json` (listas y grupos) lo escribe el ayudante
  (`instalador_acceso.c`, órdenes de `ctl/access.pz`), lo lee `acceso.c` y `accesos.c` lo aplica a las
  conexiones abiertas en cuanto cambia. `quien.c` lleva quién llama a cada módulo: para `scripts.*`
  tienen que poder el módulo y él, y lo comprueba `pueden` en `puente_scripts.c` (con `state.*` y
  `modules.use` basta el módulo). Un permiso administrativo nuevo tiene que pasar por ahí. `auditoria.c` escribe `audit.log`.
- El demonio de otra máquina (`kit/vm/src/remoto/`): `remoto.c` conecta con un token,
  `emparejar.c` lo consigue con un código y `guardados.c` lee y escribe lo guardado (`docs/vm/ADMIN.md`).
- Órdenes del cliente: `ctl/daemon.pz`, con lo nativo en el plugin `admin`
  (`kit/vm/plugins/admin.c`) y `kit/vm/src/demonio/ejecucion.c`.
- `!# module` + `!# export a, f`: un script instalado es un módulo del
  demonio; sus datos en `state/modules/NOMBRE.kbc`. `daemon.modules()` y
  `daemon.module_exists()` los listan.
- `!# app`: script instalado que no arranca el demonio; `kintsugictl run
  NAME` lo abre en la sesión del usuario con el `.kbc`
  instalado y los permisos de su token (orden `run`, polkit
  `org.kintsugi.run`). `kintsugictl run` sin nombre las lista.
- `!# permission NAME "SCOPE"`: `state.read|write|delete`,
  `scripts.view|control`, `modules.use`. Sin el demonio, el script corre
  igual: un aviso y `daemon.*` da null.
- Datos compartidos entre procesos: siempre un módulo del demonio (permiso
  `modules.use`), nunca memoria compartida. Ejemplo: `space.pz`, en Trama/`examples/interfaces/`.

## Cliente (`ctl/`)

- El lanzador en C (`ctl/src/main.c`) y casi todo lo demás en `.pz` dentro del binario:
  `ctl.pz` (órdenes), `options.pz`, `help.pz`, y bajo demanda `daemon.pz`, `dev.pz`
  (`check`, `test`), `module.pz`, `plugin.pz`, `access.pz` y `connect.pz` (con `remote_connect.pz`, que es lo que se carga). Lo que no se puede hacer en `.pz` lo da el
  módulo `ctl` (`ctl_module.c`).
- Solo muestra errores; `-d`, la información. Sale con 1 si el `.pz` no compila. No escribe
  bytecode en disco salvo con `-o FILE` (lo guarda con `parserSaveKbc` y ejecuta) o `-i`
  (solo genera `archivo.pz.kbc`).
- `shell.c`: sin archivos, una sola VM a la que se añade el bytecode de cada
  entrada. `vm_runner.c` ejecuta el bytecode.
- Las demás órdenes las ponen los complementos: `order` y `template` en su `.plugin`
  (`plugin_info.c`, `run_order` en `ctl_module.c`; `docs/vm/SDK.md`). `ctl.pz` no nombra ninguna; una palabra
  que no es orden de nadie es un error.
- Plugins de fuera: el cliente no enlaza ni conoce ninguno (tampoco Trama). Lo que
  hace falta saber de uno sin abrirlo está en su `.plugin` (`plugin_info.h`):
  `markup` (las etiquetas de los scripts son suyas), `opens .trama` (abre esos
  documentos con `KFN_PLUGIN_OPEN`; `ctl_open_document`, en `runner.c`), `window` y
  `by_name` (busca funciones del programa por su nombre). Qué biblioteca da cada
  módulo (`plugin_choice.c`): `--use` > `KINTSUGI_USE` > `kintsugictl plugin use`
  (`~/.config/kintsugi/plugins.conf`) > `lib<módulo>.so`. Pruebas:
  `PluginDescriptors` y, en Trama, `TramaBuilds`.
- `kintsugictl plugin remove NOMBRE` (`ctl/plugin.pz`) lo borra con root `instalador_complementos.c` (`plugin-remove`): solo lo que
  tiene descriptor, y no si otro `.plugin` usa su carpeta o si uno de sus programas está en marcha. Solo en el propio equipo:
  no está en `REMOTAS`. En pruebas, la carpeta es `DATOS/plugins`. Prueba: `PluginDescriptors`.

## Trama (proyecto aparte)

- Partes: `trama_core` (marcado, tema, acciones), `trama_ui` (Clay),
  `trama_app` (ThorVG + un backend de ventanas; video con FFmpeg
  opcional). `bindings/kintsugi/` es el plugin
  `trama` para scripts, una interfaz por archivo: `tk_node`, `tk_document`,
  `tk_values`, `tk_events`, `tk_watch`, `tk_view`, `tk_components`.
- **Backend de ventanas** (`src/backend.h`): `app.c` (bucle, interfaz,
  menú) no usa SDL; pide al backend los eventos ya traducidos
  (`TramaInput`: botón, rueda, tecla con `TramaKey` y nombre de SDL,
  texto, cerrar, tamaño), el puntero, tamaño y escala, `present` (los
  píxeles ARGB8888 premultiplicados del renderer) y portapapeles.
  El renderer solo dibuja en memoria. Hoy hay uno, `backend_sdl.c` (X11,
  Wayland, KMS/DRM); el sonido de los videos va aparte (`audio_sdl.c`,
  solo el audio de SDL). `trama_app_run_with_backend` acepta otro backend:
  `TramaAppBackendTests` (`tests/app_backend_test.c`) ejecuta la app con
  uno falso que simula clics, menú, teclas, portapapeles y HiDPI.
- **Menú del clic derecho**: solo tiene lo que pone la app. `ui_events.c` anota,
  al construir, la etiqueta con `menu` más interior bajo el ratón
  (`trama_ui_menu_target`). El clic derecho solo pide el menú, y app.c lo
  abre tras construir ese frame, así se usa la posición del clic. Pide las
  opciones a `TramaScope.menu` (`TramaMenuSource`: `open` y `choose`); si
  la etiqueta no da ninguna, pide las de la ventana (`value` NULL). En
  Kintsugi, `tk_view.c`: `menu={...}` se guarda en `handlers` del
  documento (`tk_document_menu`), una función se llama al abrir y
  `onSelect` va por `tk_events_call` (admite `await`).
  `widget` en `trama.window` usa el socket de Hyprland (`hyprland.c`:
  una regla para la clase antes de abrir y dispatchers al aparecer la ventana,
  buscada por PID; solo Hyprland 0.55 o posterior con configuración en Lua). Pruebas: `TramaHyprlandTests` (Hyprland falso) y
  `fuzz_hyprland`.
- Parser de `.trama` generado y guardado (`src/markup_parser.c`; regenerar
  con lemon tras cambiar `parser/markup_parser.y`).
- **Utilidades** tipo Tailwind como atributos sin valor (`<row p-4
  bg-primary/50 md:flex-col>`, `bg-x={cond}`): `markup_expand_utilities`
  (`src/markup_utilities.c`) las convierte en atributos al crear el nodo; el
  atributo escrito gana.
- **Tema** por capas (por defecto → app → usuario), recarga en vivo
  (`trama_theme_reload_if_changed`, desde `app.c`), orden `theme`
  (`src/theme_command.c`). Funciones de color
  (contraste, mezcla) solo en `theme.c`. El texto se ajusta al fondo real
  (pila `ui_tree` en `ui_frame.c`, `trama_color_readable`).
- **Movimiento**: `hover:`/`active:` (solo `background`, `color`, `border`,
  `opacity`), `opacity`, `transition`, `duration`, `delay`, `ease`. Motor en
  `src/animation.c` (clave estable por elemento, `ui_next_element_key`
  en `ui_frame.c`; también `max_fps`/`--max-fps`/`TRAMA_MAX_FPS`); en el
  navegador, CSS (`trama/` de KintsugiWed).
  Pruebas: `TramaAnimationTests` y `render_motion` (`TramaRenderTests`).
- **Componentes** en `.trama`: `<component name="Card" title="x">` (una
  raíz; `{prop}`, `<slot/>`, los atributos que no son props pasan a la
  raíz); se expanden en `markup_validate` (`markup_expand_components`,
  `src/markup_components.c`). No hay `<import>`. En scripts
  (`tk_components.c`): `trama.window("app.trama")` (`tk_page_view`: recarga
  la página en cada reconstrucción), `trama.components(fuente)` da
  `{Nombre: componente}` (`<ui.Card/>`; `"{p}"` entero pasa el valor tal
  cual) y `trama.load(fuente, valores)` una página como parte de la vista
  (`<ui>` → `<column>`, sin `<context>`). En esas páginas `bind`/`onclick`/
  `<Mayúscula/>`/`<ui.Card>` nombran globales (`program_component`).
  Pruebas: `TramaMarkupTests` (`test_components`).
  Ejemplo: `components/` de la guía.
- Una función usada como etiqueta recibe un objeto de props como primer
  argumento; `props.children` siempre es un arreglo. `onClick={() => ...}`
  acepta closures.
- **`<textarea bind=...>`**: varias líneas; Enter con sangría, Tab, flechas
  por línea, Ctrl+Home/End, Ctrl+X; una línea = un texto de Clay
  (`emit_textarea_line` en `ui_input.c`; el clic elige la línea por altura,
  `distance_to_box` en `ui_text.c`). En un script no hay límite de tamaño (`tk_values`); en
  un `.trama`, 255 bytes (`TRAMA_CONTEXT_VALUE_LENGTH`). Prueba:
  `TramaTextareaTests`. `trama.parse(texto, ruta)` da el objeto o
  `{error, line}` (`trama_plugin.c`).
- **`<canvas points={arr}>`**: grupos de x, y, radio, color 0xRRGGBB,
  opacidad (`TramaCanvasSource` en `trama_scope.h`; elemento propio de Clay
  que dibuja `renderer_thorvg.c`, un shape por color). Opciones
  `onframe`/`x`/`y` de `trama.window` (`TramaFrameInfo`, `app.h`). En
  Wayland, con `onframe` o `x`/`y` se pide X11 (`desktop_position_driver`).
  Prueba: `TramaParticles`.
- **Pantalla completa**: `trama.screen(vista, opciones)` y `--screen`; sin
  escritorio, SDL con KMS/DRM (`trama_app_screen_driver`, `backend_sdl.c`; Ctrl+Q
  cierra; no abre si no puede leer `/dev/input`, salvo con `frames`).
- **Puntero en KMS/DRM**: Trama lleva su propio puntero y dibuja el cursor
  (`render_cursor`; nunca mover el de SDL: con un ratón absoluto
  hacía que xrel llevara el cursor a la posición del dedo). Touchpad
  relativo, contacto nuevo tras una pausa sin salto, toque = clic, dos dedos
  = desplazar (`pointer_touch`/`pointer_mouse` en `backend_sdl.c`;
  `TRAMA_POINTER_SPEED`, `TRAMA_POINTER`, `TRAMA_TOUCH`,
  `TRAMA_INPUT_DEBUG`). Prueba: `tests/pointer_test.c`.
- Visor de fotogramas: `TRAMA_FPS=1`, F3 o `fps: true`
  (`src/frame_stats.c`; pruebas `TramaFrameStatsTests`, `TramaRenderTests`).

## Guía (proyecto aparte)

- Dos libros en `.trama`: `pages/language/` y `pages/trama/`; `sections.json` los ordena y
  `main.pz` los enseña.
- Ejemplos con resultado: `code-X` + `output-X` (se ejecuta y su salida debe ser esa),
  `code-X` + `preview-X` (el marcado se dibuja y debe ser el mismo que el código) y
  `script-X` (se ejecuta). Lo comprueba `TramaGuide_pages`, en Trama.

## VS Code (KintsugiCode)

- Colores, snippets, autocompletado. `daemon.js` habla con el socket del
  demonio (panel, barra de estado, hover de módulos; `module_get` vale con
  la autorización de ver y no suma a `calls`).
