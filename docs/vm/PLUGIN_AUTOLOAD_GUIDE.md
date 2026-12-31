# Cómo carga los plugins la VM

Para escribir un plugin, `docs/vm/SDK.md`: esta página es lo que hace la VM con él. El
código: `kit/vm/src/plugin_autoload.c` (cuáles valen, cuándo se abren y su
registro), `kit/vm/src/plugin_symbols.c` (qué funciones da un archivo) y
`kit/vm/src/plugin_info.c` (las carpetas y los descriptores `.plugin`).
`plugin_autoload.h` es de la VM y de sus clientes; no va en el SDK.

## Los nombres

Las funciones se encuentran por el nombre de sus símbolos exportados, sin registrarlas:

| Símbolo | Qué es |
|---|---|
| `kfn_hello_say` | `hello.say` |
| `kfn_main_wait` | `wait`, una función global |
| `kfn_say` | `say` del módulo que se llama como la biblioteca (`libhello.so`: `hello.say`) |
| `kfn_hello_say_args`, `kfn_hello_say_desc` | La firma y la descripción de `kfn_hello_say`. Si esa función no existe, son funciones: `kfn_main_args` es `args()` |
| `kfn_plugin_*` | Datos del plugin: `KFN_PLUGIN_NAME`, `_VERSION`, `_DESC` y `KFN_PLUGIN_OPEN` |

## Cuándo se abren

1. Al arrancar se leen los símbolos de cada `libX.so` de las carpetas, sin
   abrirlo: abrir uno que usa ventanas en cada script costaba ~37 ms.
2. Uno con funciones globales (`main`) se abre ya: por el nombre no se sabe
   que son de un plugin.
3. Los demás, la primera vez que un script usa uno de sus módulos
   (`plugin_autoload_module`, desde `LOAD_VAR`), que otro plugin le pide un símbolo
   (`plugin_autoload_symbol`) o que se listan todos (`vm.modules()`, `vm.has()`).

Cada uno se intenta abrir una sola vez. Al abrirlo se compara su
`KINTSUGI_PLUGIN_API_VERSION` con la de la VM; tiene que ser la misma, y si no lo es se
dice qué hacer y no se usa. Sus funciones se publican en `root` de una vez: ningún hilo
ve un módulo a medias.

## Cuáles valen

- Las carpetas son las de `KINTSUGI_PLUGIN_PATH` y después la de Kintsugi. Uno de una
  carpeta se salta si otra anterior tiene ese archivo o da uno de sus módulos. El
  demonio solo mira la de Kintsugi.
- Si varios de una carpeta dan un módulo, vale `lib<módulo>.so`.
- Lo elegido con `kintsugictl plugin use`, `--use` o `KINTSUGI_USE`
  (`plugin_autoload_prefer`) manda sobre todo lo anterior.
- `KINTSUGI_ONLY_PLUGINS="fs math"`: solo esos módulos se abren al usarlos. Lo pone
  `kintsugictl module`.

## Pruebas

`PluginDescriptors` (`tests/plugins/run.sh`, con `greeter.c` compilado de varias formas)
y `NewPlugin`.
