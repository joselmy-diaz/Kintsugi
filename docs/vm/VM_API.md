# Módulo base de la VM: `kintsugi_vm_api.h` y el plugin `vm`

La VM expone su información, sus módulos y su estado en dos capas:

- **API en C** (`kit/vm/include/kintsugi_vm_api.h`, `kit/vm/src/vm_api.c`):
  la usan los plugins `.so` para leer la VM sin tocar sus structs internos
  (`VM`, scheduler, registro de plugins).
- **Plugin `vm`** (`kit/vm/plugins/vm.c`): la misma información para los
  scripts. Es una capa fina sobre la API en C.

Todo es seguro entre hilos.

## Desde un script

```js
!# import "vm"
console.log(vm.version());              // "1.0.0"

var info = vm.info();
// {version, api_version, value_model, platform, plugins_dir, in_daemon, jit}
// jit: "off", "on" o "always" (KINTSUGI_JIT; "off" en el demonio y sin JIT)
console.log(info.platform, info.value_model);   // linux-x86_64 KV64

for (m in vm.modules()) {               // [{name, plugin, functions}]
    console.log(m.name, m.functions);
}

for (f in vm.functions("console")) {    // null si el módulo no existe
    console.log(f.name, f.description); // f.args: [{name, type, required}]
}

if (vm.has("trama.window")) { ... }     // "print" para una función global

var s = vm.state();
console.log(s.call_depth, s.memory_kb);
```

`vm.state()` devuelve:

| Clave | Qué es |
|---|---|
| `stack_depth`, `stack_capacity` | pila de esta VM |
| `call_depth`, `call_depth_max` | llamadas anidadas y el límite (256) |
| `pending_waiters` | waiters de esta VM que aún no terminan |
| `scheduled` | la VM está en el scheduler (p. ej. en el demonio) |
| `instructions`, `cpu_ms`, `lifetime_s` | datos del scheduler (solo si `scheduled`) |
| `vm_tasks`, `workers` | VMs en el scheduler y sus hilos |
| `waiters_active`, `waiters_completed` | waiters de todo el proceso |
| `memory_kb` | memoria residente del proceso (`/proc/self/statm`) |
| `objects` | objetos vivos del programa (arreglos, objetos, textos...): si sube sin parar, algo no se suelta |
| `jit_loops` | bucles y funciones de este programa ya compilados a código máquina (JIT) |

Los tipos de los argumentos (`args[i].type`) son `any`, `number`, `string`,
`bool`, `array` y `rest`.

### Memoria raíz: `vm.memory`

`root` es lo que comparten todas las VMs del proceso: el contexto (variables
globales) de cada VM con su nombre y los módulos de los plugins.

```js
!# import "vm"
vm.memory()                      // [{name, type}]
vm.memory("nombre")              // ese valor (el mismo objeto, no una copia)
vm.memory_set("nota", {a: 1})    // true; queda en root para siempre
```

Es la memoria del propio proceso y no pide permiso. En un script instalado
no vale (da `null`/`false`): la memoria de los scripts del demonio se ve con
`daemon.memory`, que necesita `memory.read` (contraseña de administrador;
ver `docs/implementation/memoria-y-depurador.md`). Si otra VM del proceso
corre a la vez en otro hilo, leer su contexto mientras lo cambia no es
seguro.

### Ejecutar otro código: `vm.run`

```js
!# import "vm"
var r = await vm.run("console.log(6 * 7);");
console.log(r.ok, r.output);            // true "42\n"
var slow = await vm.run("while (true) { }", {timeout: 1});
console.log(slow.timed_out);            // true
```

`vm.run(código, opciones)` escribe el código en un archivo temporal y lo
ejecuta `kintsugictl` en otro proceso (con su propio grupo de procesos). Es
una espera (como `open_file`): el script y su ventana siguen mientras tanto,
y un error o un bucle sin fin no los tumban. El resultado:

| Clave | Qué es |
|---|---|
| `ok` | terminó a tiempo con código 0 (un error de sintaxis o de ejecución sale con 1) |
| `output` | stdout y stderr juntos, sin colores (hasta 1 MiB; `truncated` si había más) |
| `code` | código de salida (128 + señal si se terminó) |
| `timed_out` | pasó el plazo y se terminó el proceso |

Opciones: `timeout` (segundos, 10; se cumple exacto aunque el proceso no
escriba nada), `window` (`false`: la ventana que abra no se ve y se
cierra enseguida; `true`: su ventana de verdad) y `dir` (carpeta del archivo
temporal, relativa al script, para que sus rutas `./` valgan; por defecto
`$TMPDIR` o `/tmp`) y `file` (un `.pz` que ya existe, relativo al script: se
ejecuta ese en su sitio, sin código ni archivo temporal; lo usa `kintsugictl
test`). El programa es `KINTSUGI_CLI`, o el propio proceso si
es `kintsugictl`, o `kintsugictl` del `PATH`. No vale en el demonio. Lo usa
los ejemplos de la guía (proyecto KintsugiGuide).

- `cancel(w)` sobre la espera mata el proceso (todo su grupo) y la espera da
  `null`.
- **Permisos**: si el script tiene permisos temporales del demonio (`!#
  permission`, `!# connect`), `vm.run` pide un pase (`delegate`) y se lo da al
  hijo en `KINTSUGI_GRANT`. El hijo hereda sin preguntar a polkit lo que su
  padre ya tiene; lo demás se pregunta como siempre (`docs/implementation/vm-demonio.md`).
- El hijo lleva `KINTSUGI_RUN_CHILD=PID` (el del padre) y escribe su salida
  línea a línea, así que lo que escribió antes de morir llega a `output`.
- Si el padre muere (también con SIGKILL), el hijo y su grupo terminan: el
  plazo lo vigila el padre y sin él no habría quien lo parase
  (`ctl/src/parent_watch.c`, prueba `VmRunHuerfano`).

## Desde un plugin en C

```c
#include "kintsugi_sdk.h"

KFN_FUN(mio_estado) {
    KvmState st;
    kvm_state(kctx_vm(ctx), &st);
    if (st.call_depth > 200) { /* casi en el límite */ }

    if (!kvm_has("trama.window")) { /* sin interfaz */ }

    KValue mods = kvm_modules();      // referencia nueva
    ...
    dc_release(mods);
    return KV_NULL;
}
```

| Función | Devuelve |
|---|---|
| `kvm_info(vm, &info)` | `KvmInfo`: versión, modelo de valores, plataforma, carpeta de plugins, demonio |
| `kvm_script_path(vm)` | Ruta absoluta del `.pz` que ejecuta la VM, o `NULL` (la shell) |
| `kvm_path(vm, path, out, size)` | La ruta que hay que abrir: las relativas, desde la carpeta del script, como hace `fs`. `false` si no cabe |
| `kvm_in_daemon(vm)` | `true` si es un script instalado en el demonio. Para no dejar usar una función allí, `kfn_outside_daemon(ctx, "mod.fn")`, que además lo dice |
| `kvm_state(vm, &st)` | `KvmState`: los campos de la tabla de arriba |
| `kvm_modules()` | arreglo `[{name, plugin, functions}]` ordenado por nombre |
| `kvm_functions(module)` | arreglo de funciones, o `KV_NULL` si no existe |
| `kvm_has("mod.fn")` | `true` si la función existe |
| `kvm_info_value(vm)`, `kvm_state_value(vm)` | lo mismo que `kvm_info`/`kvm_state`, como objetos |
| `kvm_arg_type_name(type)` | nombre de un `ArgType` |
| `kvm_value_type(v)` | `"null"`, `"boolean"`, `"number"`, `"string"`, `"array"`, `"object"`, `"function"`, `"waiter"` u `"other"` (la función `type(x)`) |
| `kvm_root_list(vm)`, `kvm_root_get(vm, name)`, `kvm_root_set(vm, name, v)` | `vm.memory` y `vm.memory_set` (no valen dentro del demonio) |
| `kvm_exit(vm, code)`, `kvm_exit_requested(vm, &code)` | `exit(code)`: para la VM para siempre (tampoco sigue desde `vm_call`); quien la ejecuta sale con el código |
| `kvm_set_script_args(argc, argv)`, `kvm_script_args()` | Los argumentos del script (`args()`): los pone el cliente con lo de detrás de `--` |

Las funciones que devuelven `KValue` dan una referencia nueva. `KVM_API_VERSION`
sube si cambian `KvmInfo` o `KvmState`.

Los módulos y funciones salen del registro de plugins (las funciones `kfn_`),
por lo que `vm.functions` y `vm.has` ven lo que cargó el cargador de plugins.
