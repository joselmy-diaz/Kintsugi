# Plugins fuera de Kintsugi (el SDK)

Un plugin puede vivir en su propio proyecto y compilarse sin el código de
Kintsugi. Así lo hacen Trama, Karakuri y KintsugiPlugins (`terminal`, `pick`,
`process`, `dbus`, `http` y `learn`). Cómo lo carga la VM:
[`PLUGIN_AUTOLOAD_GUIDE.md`](PLUGIN_AUTOLOAD_GUIDE.md).

## Empezar

```sh
kintsugictl init --plugin hello     # crea hello/ con todo lo de esta página
cd hello && cmake -B build && cmake --build build && ctest --test-dir build
```

La plantilla está en `ctl/template_plugin/`; la prueba `NewPlugin` crea uno, lo
compila y lo prueba. Lo mínimo es esto:

```cmake
find_package(Kintsugi CONFIG REQUIRED)
kintsugi_add_plugin(hello hello.c)     # con hello.plugin al lado
```

```c
#include "kintsugi_sdk.h"

KFN_PLUGIN_NAME("hello");

KFN_DESC(hello_say) { return "Says hello: say(name)"; }
KFN_FUN(hello_say) {
    (void)ctx; (void)self;
    const char* name = kfn_text(args, 0);
    if (!name) { LOG_ERROR("hello.say needs a name"); return KV_NULL; }
    return dc_string_new(name);
}
```

`kintsugi_add_plugin(NOMBRE archivos...)` deja `libNOMBRE.so` y
`NOMBRE.plugin` en `<compilación>/plugins` y los instala. Las demás bibliotecas
se añaden con `target_link_libraries(NOMBRE PRIVATE ...)`. Quien prefiera
hacerlo a mano enlaza `Kintsugi::plugin`.

## Lo que da el SDK

Todo entra con `#include "kintsugi_sdk.h"`. Lo que casi todos los plugins necesitan:

| Para | Función |
|---|---|
| Declarar una función | `KFN_FUN(mod_name)`, y si se quiere su firma `KFN_ARGS` y su descripción `KFN_DESC` |
| Leer un argumento | `kfn_arg(args, i)`, `kfn_text(args, i)`; con nombre, tipo y valor por defecto, `argsNew`, `argAdd`, `argsParse`, `argNamed` y `argRest` |
| Leer `{opciones}` | `kfn_option(options, "x")` y `kfn_option_text(options, "x")` (null y `NULL` si no están o no hay opciones) |
| Números | `kv_number_or(v, 80)`, y `kv_num_value(3.0)` para devolver `3` y no `3.0` |
| Hacer un objeto | `kfn_put(object, "name", dc_string_new("Ana"))`: suelta la referencia del valor |
| Una ruta del script | `kvm_path(vm, "data/a.txt", out, sizeof out)`: las relativas, desde su carpeta |
| Que no valga en el demonio | `if (!kfn_outside_daemon(ctx, "hello.open")) return KV_NULL;`: allí los permisos del script no cubren archivos, procesos ni la red. `kvm_in_daemon(vm)` solo lo pregunta |
| Bytes en un texto | `base64_encode` y `base64_decode` (con `malloc`) |
| Llamar al programa | `vm_call`, `vm_is_callable`, `vm_global_get`... (`kintsugi_calls.h`) |
| Un error | `LOG_ERROR("hello.say: ...")`: sale con el archivo y la línea del programa |

`args`, lo que sale de `kfn_*` y lo que hay en `Args` es prestado: no se suelta. Lo que
devuelve la función es una referencia nueva. Un valor que se use después de llamar al programa
(`vm_call`) hay que retenerlo (`dc_retain`): durante la llamada pueden liberarse los objetos que solo se
usan entre sí. Un plugin con su propio bucle puede llamar a `dc_collect_idle()` en un buen momento (Trama,
tras mostrar cada fotograma).

## Funciones con `await`

Una función que tarda no debe bloquear: devuelve una espera (`waiter.h`,
`waiter_easy.h`) y el script la recibe con `await`.

```c
BEGIN_WAITER_CONTEXT(Later)
    uint64_t when;
END_WAITER_CONTEXT(Later)

WAITER_CHECK(Later)    { return waiter_now_ns() >= ctx->when; }   // ¿ya?, sin bloquear
WAITER_COMPLETE(Later) { (void)ctx; return dc_string_new("done"); } // el resultado
WAITER_DEFAULT_CLEANUP(Later)                                     // libera ctx

KFN_FUN(hello_later) {
    (void)args; (void)self;
    LaterContext* later = WAITER_NEW_CONTEXT(Later);
    later->when = waiter_now_ns() + 500000000ull;
    WaiterSpec spec = WAITER_SPEC(Later, later, "hello.later");
    spec.vm = kctx_vm(ctx);
    spec.deadline_ns = later->when;      // no se mira antes
    return waiter_start_spec(&spec);
}
```

- Las tres corren en el hilo de las esperas, no en el del script: lo que
  comparten con otro hilo va con atómicos o un candado.
- Si el trabajo lo hace un hilo del plugin:
  `return waiter_start_wake(kctx_vm(ctx), WAITER_SPEC(Later, later, "hello.later"));`,
  y ese hilo llama a `waiter_wake()` al terminar.
- Si avisa un descriptor (una tubería, un socket), `waiter_start_fd(vm, spec, fd)`.
- `WAITER_CLEANUP` se llama siempre una vez, también si se cancela (`cancel(w)`,
  el script termina): ahí se corta el trabajo. Un hilo propio se para con
  `atexit`. Ejemplos completos: `http/` y `dbus/` de KintsugiPlugins.

## Dónde está el SDK

- El instalado con Kintsugi: `<prefijo>/lib/cmake/Kintsugi` y
  `<prefijo>/include/kintsugi`.
- El de una carpeta de compilación, sin instalar nada:
  `-DKintsugi_DIR=/ruta/Kintsugi/out/build/debug-asan`.

`find_package` da también `Kintsugi_CTL`, `Kintsugi_VM`, `Kintsugi_DAEMON` y
`Kintsugi_INSTALLER` (los programas, para las pruebas), `Kintsugi_PLUGINS_DIR`
(donde ese Kintsugi busca los plugins) y `Kintsugi_SANITIZER`: un plugin tiene
que llevar el mismo sanitizer que la VM que lo abre (`Kintsugi::plugin` ya lo
pone) y, con sanitizer, el mismo compilador.

## El archivo `NOMBRE.plugin`

Va junto a `libNOMBRE.so`. Con él, el compilador sabe que el módulo existe:

```
module hello
```

| Clave | Qué dice |
|---|---|
| `module NOMBRE` | El módulo que da; hay que importarlo (`!# import "NOMBRE"`) |
| `window yes` | Los programas que lo usan abren una ventana (en el menú, sin terminal) |
| `markup yes` | Las etiquetas de los scripts (`<row gap="8"/>`) son llamadas a su función `element(etiqueta, atributos, hijos)` |
| `confined yes` | Vale en un módulo que solo ve sus carpetas (`kintsugictl module`): sus archivos son los de ellas, y no abre programas ni la red |
| `opens .EXT` | Abre los archivos que acaban así: `kintsugictl x.EXT` (ver abajo); se puede repetir |
| `by_name FUNCIÓN` | Esa función busca funciones del programa por su nombre (`vm_global_get`): el programa que la usa los guarda todos. Con `by_name FUNCIÓN text`, solo si se la llama con un texto literal. Se puede repetir |
| `order NOMBRE PROGRAMA TEXTO` | `kintsugictl NOMBRE` ejecuta ese programa (ver «Órdenes y plantillas»); se puede repetir |
| `template NOMBRE CARPETA TEXTO` | `kintsugictl init --template NOMBRE` copia esa carpeta; se puede repetir |

Las claves que no se conocen se ignoran. Kintsugi no tiene nada escrito para un
plugin en concreto: lo que necesita saber de él está aquí o en lo que exporta.

## Abrir archivos (`opens`)

Con `opens .page` en el descriptor, `kintsugictl x.page` llama a esta función del
plugin, sin ejecutar ningún script (`kintsugi_plugin_api.h`):

```c
KFN_PLUGIN_OPEN(path, options) {            // path: la ruta real del archivo
    bool check = kv_is_true(dc_dict_get(options, "check"));
    ...
    return 0;                               // el código de salida; si no es 0, ya dijo por qué
}
```

`options` es un objeto con lo que se pidió en la línea de órdenes; lo que no se dio
no está o es `null`: `theme`, `capture` (textos), `width`, `height`, `frames`,
`max_fps` (números), `check` y `screen` (`true` o `false`).

## Comprobar las etiquetas (`markup yes`)

`kintsugictl check` no ejecuta el programa: le pasa sus etiquetas al plugin que da el marcado, si este exporta
esta función (`kintsugi_plugin_api.h`). Sin ella, `check` solo compila.

```c
KFN_PLUGIN_CHECK_MARKUP(element, report, data) {
    if (strcmp(dc_string_chars(dc_dict_get(element, "tag")), "row") != 0) report(data, element, "unknown tag");
}
```

- `element` es `{tag, attributes, children}`. Un atributo es `{name, value}` si está escrito tal cual (`gap="8"`,
  `gap={8}`), `{name, unknown: true}` si sale de una expresión (`gap={n}`) o `{spread: true}` donde hay un `{...objeto}`.
- `children` son elementos iguales y textos. Lo que sale de una expresión o de un componente no está: esos
  elementos llegan en otra llamada, porque no se sabe quién los contiene.
- `report` dice un error de `element` o de uno de dentro; el archivo y la línea los pone `kintsugictl`. Di solo lo que
  sea un error valga lo que valga lo desconocido. Ejemplo: `bindings/kintsugi/src/tk_check.c` de Trama.

## Órdenes y plantillas

`kintsugictl` es la única orden que se escribe: un complemento no pone la suya en `bin/`, la
añade con `order`. Aparece en `kintsugictl --help` al instalarlo y desaparece al quitarlo.

```
order hello hello/say.pz Says hello
template small hello/template A small project
```

- La ruta empieza en la carpeta del `.plugin` y no lleva espacios. Lo de detrás es lo que dice la
  ayuda. Los programas y las plantillas van en una carpeta al lado, con el nombre del
  complemento: así valen igual instalados y en la carpeta de compilación.
- El programa es un `.pz`, un `.kbc` o un ejecutable. Recibe lo que se escribió detrás de la orden
  (`args()` en un `.pz`), con la misma entrada y salida, y su código de salida es el de
  `kintsugictl`. En `KINTSUGI_CLI` está el `kintsugictl` que lo llamó.
- Su ayuda la da él: `kintsugictl hello --help`.
- Las órdenes de `kintsugictl` ganan a una con el mismo nombre. Entre complementos, gana la primera
  carpeta de `KINTSUGI_PLUGIN_PATH`.
- Un `.plugin` sin `module` ni biblioteca también vale, si añade una orden o una plantilla.
- En los archivos de una plantilla, `{{title}}` es el nombre de la carpeta que se crea
  (`{{title_json}}`, entre comillas), y las líneas que empiezan por `{{module}}` o
  `{{no-module}}` solo van con `--module` o sin él.

`kintsugi_add_plugin` no instala esa carpeta: hace falta un
`install(DIRECTORY hello DESTINATION ${Kintsugi_PLUGINS_DIR})`. Prueba: `PluginDescriptors`.

## Usar otro plugin desde C

`plugin_autoload_symbol("hello", "hello_c_function")` abre, si hace falta, el plugin
que da ese módulo (el que se haya elegido, ver abajo) y devuelve la función, o `NULL`.
Así un plugin usa a otro sin enlazarlo. Las funciones que ven los scripts (`kfn_`)
están en el objeto del módulo: `kvm_root_get(vm, "hello")`. El contrato (los tipos) lo
publica el plugin que da la función.

## Elegir qué biblioteca da un módulo

Dos plugins pueden dar el mismo módulo: otra versión, una compilación más pequeña...
Con los dos instalados se usa `lib<módulo>.so`, o el que se elija:

```sh
kintsugictl plugin                           # los que hay y los que se usan
kintsugictl plugin hello                     # cuál da hello, su versión y los demás
kintsugictl plugin use hello hello-small     # libhello-small.so, desde ahora
kintsugictl plugin use hello ~/dev/libhello.so
kintsugictl plugin reset hello
kintsugictl plugin remove hello-small        # borra los archivos del instalado (pide la contraseña)
kintsugictl --use hello=hello-small app.pz   # solo esta vez (o KINTSUGI_USE=hello=hello-small)
```

`use` lo prueba antes de guardarlo en `~/.config/kintsugi/plugins.conf`. `--use` y
`KINTSUGI_USE` (varios, separados por `:`) mandan sobre lo guardado. El programa no
cambia. Para que salga en la lista, la otra compilación lleva su `hello-small.plugin`.

## Ventanas

Un plugin que abre ventanas lee del entorno lo que pide quien lanza el programa:

| Variable | Qué pide |
|---|---|
| `KINTSUGI_ROUTE` | Dónde se abre (`kintsugictl 'app.pz#/notes/3'`) |
| `KINTSUGI_WINDOW_CLASS` | La clase de la ventana de una app instalada (`kintsugi-NOMBRE`), para su icono |
| `KINTSUGI_RUN_WINDOW` | La pone `vm.run`: `yes`, o `no` si la ventana no se tiene que ver y se cierra enseguida |
| `KINTSUGI_RUN_CAPTURE` | La pone `vm.run`: el PNG donde dejar el último fotograma |

## Probarlo e instalarlo

- Sin instalar: `KINTSUGI_PLUGIN_PATH=/ruta/plugins kintsugictl app.pz`
  (varias carpetas, separadas por `:`; van antes que la de Kintsugi). El
  demonio no la mira: solo carga los plugins instalados.
- Quitarlo: `kintsugictl plugin remove NOMBRE` borra `NOMBRE.plugin`, `libNOMBRE.so` y la carpeta `NOMBRE/`, y nada más: lo que
  se instale con otro nombre se queda. No lo hace con un programa de esa carpeta en marcha.
- Instalado: copiar los dos archivos a `Kintsugi_PLUGINS_DIR`.
- `KINTSUGI_PLACE="the browser: http"`: al compilar para un sitio que solo
  tiene esos módulos, importar otro es un error con su línea.

## De la versión 2 a la 3

Se compila otra vez con el SDK nuevo. Lo que ya no está:

| Antes | Ahora |
|---|---|
| `argKey` | Un objeto de opciones: `kfn_option` |
| `argGet(a, i)` | `argNamed(a, "name")` |
| `argsPrint`, `waiter_tag`, `waiter_id` | Nada: no los usaba nadie |
| `KFN_RETURN` | Nada: nadie leía el tipo; se dice en `KFN_DESC` |
| `waiter_start`, `waiter_start_vm`, `WAITER_START`, `WAITER_START_VM` | `waiter_start_spec`, `waiter_start_wake` o `waiter_start_fd` |
| `#include "plugin_autoload.h"` | `#include "kintsugi_sdk.h"`: el cargador es de la VM |

## Compatibilidad

- Es público lo que se incluye desde `kintsugi_sdk.h`. Las demás cabeceras de
  `kit/vm/include` no van en el SDK y cambian sin avisar.
- Lo público no cambia de forma; lo nuevo se añade. Si hay que quitar o cambiar
  algo, sube `KINTSUGI_PLUGIN_API_VERSION` (hoy, 3). La VM solo abre los plugins de su
  misma versión; a los demás los rechaza y dice que hay que compilarlos otra vez con su SDK.
- `struct VM` no se ve: su estado se lee con `kvm_*` y `vm_*`
  (`kintsugi_calls.h`, `kintsugi_vm_api.h`).
