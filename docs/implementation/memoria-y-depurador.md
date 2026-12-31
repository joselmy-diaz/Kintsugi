# Memoria de las VMs y depurador

Meta: ver y cambiar la memoria de una VM mientras corre (fase 0, hecha) y,
sobre eso, un depurador con puntos de parada, paso a paso y variables, que
se use desde **VS Code** (DAP) y desde una **ventana de Trama**.

## Fase 0: memoria raíz (hecha)

### Qué es la memoria raíz

`root` (`kit/vm/src/engine/root.c`) es un diccionario por proceso que
comparten todas las VMs: el contexto (las variables globales) de cada VM con
su nombre, los módulos de los plugins y lo que los plugins ponen con
`vm_root_put`. Sus valores son inmortales y se escriben con `root_lock`.

En el demonio, `root` tiene el contexto de cada script instalado
(`$demonio$NOMBRE`): leerlo es ver la memoria de todos los scripts. Por eso
allí hace falta la contraseña de administrador.

### En el propio proceso: `vm.memory`

| Script | Qué hace |
|---|---|
| `vm.memory()` | `[{name, type}]` de `root` |
| `vm.memory("nombre")` | Ese valor (el mismo objeto, no una copia) |
| `vm.memory_set("nombre", valor)` | Lo pone en `root` (queda para siempre) |

No pide permiso: es la memoria del propio proceso. Dentro del demonio no vale
(`kdemonio_es_script`), porque saltaría el permiso. API en C:
`kvm_root_list`, `kvm_root_get`, `kvm_root_set`, `kvm_value_type`
(`kintsugi_vm_api.h`). Si otra VM del proceso corre en otro hilo, leer su
contexto mientras lo cambia no es seguro (documentado; en el CLI casi siempre
hay una sola VM).

### En el demonio: `memory`, `memory_get`, `memory_set`

| Petición | Respuesta |
|---|---|
| `memory` | `{root: [{name, type}], scripts: [{name, state, running}]}` |
| `memory_get NAME` | `{value: {var: {type, value}}}`: las variables globales del script |
| `memory_get NAME VAR` | `{value: {type, value}}` |
| `memory_set NAME VAR JSON` | Cambia una variable que ya existe; `value` es lo que había |

- Cliente: `kintsugictl memory [NAME [VAR]] [--json]` y
  `kintsugictl memory set NAME VAR JSON`.
- Scripts sin instalar: `daemon.memory()`, `daemon.memory(n)`,
  `daemon.memory(n, var)`, `daemon.memory_set(n, var, valor)` (por el
  socket). En un script instalado dan `null` con un error en el registro.
- Las funciones salen con `type: "function"` y `value: null`; los nombres
  internos del compilador (`$props0`...) no salen. Solo las variables
  globales: las locales de una función que se está ejecutando, en la fase 2.
- Límite de una respuesta: 512 KB (`KMEMORIA_VALOR_MAX`, cabe en una línea
  del protocolo).

**Autorización** (`procesar_copia`, `protocolo.c`): root, o la acción de
polkit `org.kintsugi.memory` (`auth_admin_keep`; una vez concedida vale para
toda la conexión), o los permisos `memory.read` / `memory.write` sobre ese
script. Los permisos se piden con `request` (acción
`org.kintsugi.temporary-admin`, `auth_admin`) o van en el token de un script
instalado. El resumen (`memory`) necesita alcance `"*"`. Cada `memory_set`
queda en el registro del demonio con el PID y el uid.

**Sin carreras**: nunca se lee una VM mientras otro hilo la ejecuta.

- Un script en el scheduler se toma **entre dos cuantos** con
  `vm_scheduler_with` (`scheduler.c`): el mismo CAS sobre `assigned_worker`
  que hacen los workers (con el candado del scheduler, así `detach` no la
  libera a la vez), `vm_set_current` y, al terminar, un `release` para el
  siguiente worker. Si no se puede tomar en 2 s (un cuanto que no acaba: una
  llamada que bloquea), la respuesta es `busy`. Sin `D.lock` mientras espera:
  el worker puede necesitarlo para acabar su cuanto.
- Un módulo que sirve tiene su propio hilo: la petición va a su cola
  (`KLL_MEM_LEER` / `KLL_MEM_PONER`, `modulos.c`) y se entrega como sus
  llamadas. Se ve también lo que no exporta; tras cambiar algo se guardan sus
  datos (`guardar_si_cambio`).
- `memory_set` usa `vm_global_set`: cambia el valor en su celda (las cachés
  de variables del executor siguen valiendo) y sube `state_version` (una
  vista de Trama se rehace).

Pruebas: «Memoria de las VMs» en `tests/demonio/run.sh`
(`memtarget.pz`, un bucle que corre mientras se lee y se cambia, y `store`),
`tests/lenguaje/vm_module.pz` y `memory*` en `tests/fuzz/fuzz_daemon.py`.

## El depurador (plan)

### Qué falta hoy

- **Parar un script del demonio**: el scheduler no tiene un estado "en pausa".
- Las líneas y los nombres de las locales (fase 1) solo están al ejecutar un `.pz` directamente.

### Arquitectura

```
VS Code ──DAP──> adaptador (extension) ─┐
                                        ├─ JSON por líneas (orders, events) ─> kintsugictl debug app.pz
partinIde (src/debug.pz) ───────────────┘
```

Un solo protocolo y varias interfaces encima.

### Fase 1: líneas y nombres de las locales, en memoria (hecha)

- **No va en el `.kbc`**: el formato no cambia. La tabla existe en
  memoria cuando se compila y ejecuta un `.pz` directamente
  (`kintsugictl app.pz`). Al compilar a `.kbc` (`-i`, `-o`), el compilador
  la escribe aparte en `NOMBRE.kbc.map` (JSON, `src/bytecode_debug.c`:
  `bcDebugSave`/`bcDebugLoad`) con el tamaño y un hash FNV-1a del código;
  `deserializeBc` lo lee si está y es de ese código (uno viejo se ignora).
  Así `kintsugiVm`, `kintsugictl run` y la VM web (`vm.load(kbc,
  { debugMap })`, que la página pide junto al `.kbc`) dicen
  archivo y línea. Sin `.map` (o en la shell), `[pc]`.
- Cada token sabe su línea y su archivo (`Token.line`/`file`,
  `token_position_begin`/`end` en `TokenClassifier.c`, anidable para el
  escáner de Trama dentro de `{...}`); las palabras clave y los símbolos,
  que son tokens compartidos, se copian por posición (`token_at_position`).
- `compiler/compiler.c` llama a `bcSetPosition` antes de cada token; al emitir un
  opcode, `bcMark` apunta `(bloque, posición, línea, archivo)` si la línea
  cambió. `piece_link` lo pasa a posiciones finales (`piece_build_debug`):
  `BcDebug` con la tabla `pc → línea` ordenada, los archivos (incluidos con
  `include`), y por función su rango, nombre y nombres de locales por
  posición (`BcDebugFunction`).
- `parserTakeDebug()` la entrega; `vm_runner_execute` la deja en
  `vm->bytecode->debug`. Búsqueda: `bcDebugWhere(pc)` y
  `bcDebugFunctionAt(pc)` (binaria).
- De regalo: los errores en tiempo de ejecución dicen `app.pz:12:` o
  `app.pz:7 (in greet):` (`vm_where` en `vm_log.c`, macro `VM_ERROR` del
  executor); sin tabla, `[pc]` como antes. También los de los plugins:
  `vm_log.h` redefine `LOG_ERROR`/`LOG_WARN` (DataCore no se toca) para
  pasar por `kvm_log`, que antepone el sitio de la VM que se está
  ejecutando en ese hilo (`kvm_current_swap` en `vm_execute_run`); los de
  Trama, con `TK_ERROR` (`tk_error.h`). Tras "'x' is not defined" o
  "has no method", el "cannot call null" de la misma instrucción se calla.
- Los errores al compilar (`token_report` en `TokenClassifier.c`):
  `❌ app.pz:12: mensaje`, la línea del código leída del archivo y las
  pistas debajo. Sintaxis (`syntaxError`, `compiler/syntax.c`), marcado,
  directivas y módulos (`Preprocessor.c`, `modules/`, con
  `token_report_here` para saber el token actual). La shell compila como
  un `shell.pz` que no existe: sin sitio.

### Fases 2 y 3: parar, pasos, valores y `kintsugictl debug` (hechas)

Cómo se usa, en [docs/vm/DEBUG.md](../vm/DEBUG.md); cómo está hecho, en [internos.md](internos.md) (Executor). Cambió respecto
al plan: ni opcode nuevo (`OP_BREAK`) ni socket. La VM va instrucción a instrucción si alguien la depura (unas 2× más lenta;
sin depurar, las mismas instrucciones que antes), y las órdenes van por dos archivos de una carpeta privada, que también se
leen desde otro equipo con su terminal. Lo usa partinIde.

Queda: cambiar un valor con el programa parado, evaluar una expresión, puntos con condición y los scripts del demonio (el
estado «en pausa» en el scheduler y `debug_attach`).

### Fase 4: VS Code (DAP)

- `contributes.debuggers` con tipo `kintsugi` y un adaptador dentro de la
  extensión de VS Code, que es otro proyecto (`DebugAdapterInlineImplementation`)
  que traduce DAP ⇄ KDP. Sin procesos aparte.
- `launch` (`program`: un `.pz`; lanza `kintsugictl debug`) y `attach`
  (`script`: un script del demonio; usa `daemon.js`).
- Puntos de parada en `.pz`, pila, variables (con objetos desplegables),
  cambiar valores, y la consola de depuración para `evaluate`.

### Fase 5: ventana de Trama

- Un programa `.pz` con Trama (en `lib/`, `!# import "debugger"`, o
  `kintsugictl debug --window app.pz`): código con la línea actual marcada
  (un `<textarea>`, sin editar), botones
  continuar / paso / salir, pila, variables en árbol y la salida.
- Habla KDP con un plugin `debug` nuevo (`debug.launch(ruta)`,
  `debug.attach(nombre)`, `debug.request(sesión, orden)` como espera y los
  eventos como esperas), sobre el mismo cliente de socket que usa `daemon`.
- La vista de la memoria del demonio (fase 0) se puede hacer ya, antes que el
  resto: tabla de scripts y sus variables con `daemon.memory`, refrescando
  con `trama.watch`.

### Orden y pruebas

1. Fase 1 (hecha: tabla en memoria).
2. Fase 2 + 3 juntas, probadas con el cliente en Python (ASan y TSan: la
   pausa y el canal de control son el punto delicado).
3. Fase 4 (lo más usado) y fase 5.

### Decisiones abiertas

- ¿`debug_attach` con su propio permiso (`memory.debug`) o con
  `memory.write`? (propuesto: `memory.write`).
- Un script del demonio parado en un punto de parada no atiende sus waiters
  ni, si es un módulo, sus llamadas (que darían `timeout`): ¿se avisa a
  quien llama o se deja?
- Con el JIT de la fase 2 de `jit.md` (código nativo), los puntos de parada
  necesitan volver al executor en esas líneas.
- Recarga en caliente (`recarga-en-caliente.md`): los puntos de parada de un
  archivo que se recarga se vuelven a poner por línea.
