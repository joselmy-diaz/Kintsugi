# Kintsugi

Lenguaje de scripts (`.pz`) con compilador a bytecode, VM en C y demonio (`kintsugid`).
Los demás proyectos están en `~/Desktop/KintsugiProjects/`, cada uno con su git, y aquí se
citan por su carpeta: Trama (interfaces `.trama`), Karakuri (juegos 2D), KintsugiPlugins
(`terminal`, `pick`, `dbus`, `http`, `process`, `watch`, `learn`), KintsugiWed (VM web y un servidor
pequeño para probar), KintsugiServer (el servidor completo: sitios, módulos, cuentas), KintsugiGateway (pasarela), KintsugiMcp (`kintsugictl mcp`:
que una IA ejecute código y vea valores), partinIde (el editor, con depurador y redes neuronales), KintsugiCode (VS
Code) y KintsugiGuide («Guía/»). Usan el SDK (`docs/vm/SDK.md`): Kintsugi no los
compila ni los nombra en su código.

Antes de tocar un área, leer su sección en `docs/implementation/internos.md` (o en
`docs/implementation/vm-demonio.md` si es el demonio). Para escribir `.pz` o `.trama`: `docs/ai-guide.md`.

## Reglas

- Responder en español. Comentarios y documentación, en español.
- Lo que ve quien usa el programa va en inglés: mensajes, ayuda, órdenes, opciones, API de
  los scripts, claves JSON, nombres de archivos, ejemplos y pruebas.
- `kintsugictl` es la única orden que escribe quien lo usa: un proyecto añade la suya, no pone programas en `bin/`.
- Cada cosa tiene un solo nombre: sin alias ni compatibilidad con versiones anteriores. Lo que
  no existe (directiva, orden, opción) es un error, no se ignora.
- Antes de dar algo por terminado, pasan **ASan y TSan**.
- `kit/DataCore` es un submódulo de otro repositorio: no modificarlo.
- **No abrir el emulador de Android.** Lo del teléfono se compila y lo prueba quien lo usa, en el suyo.
- No instalar ni arrancar el demonio en el sistema sin pedirlo. Commit o push, solo si se pide (rama `master`).
- Datos compartidos entre procesos: un módulo del demonio, nunca memoria compartida.
- El núcleo (VM, demonio, `ctl.pz`) lleva solo lo necesario para arrancar, ejecutar y la seguridad. Lo
  accesorio va en un módulo aparte que se carga al usarlo (como `ctl/daemon.pz` o `ctl/access.pz`).
  Antes de escribir C nuevo, mirar si puede ser un módulo de `lib/`.

## Compilar y probar

```sh
cmake --preset debug-asan && cmake --build --preset debug-asan && ctest --preset debug-asan
cmake --preset debug-tsan && cmake --build --preset debug-tsan && ctest --preset debug-tsan
ctest --preset debug-asan -R NombrePrueba        # una sola prueba
```

- Los otros proyectos usan los mismos presets, desde su carpeta y en este orden: Kintsugi,
  KintsugiPlugins, Trama, Karakuri. `cmake --install out/build/<preset>` deja el plugin en ese
  Kintsugi; `KINTSUGI_PLUGIN_PATH=carpeta` lo usa sin instalarlo.
- Binarios en `out/build/<preset>/`: `kintsugictl`, `kit/vm/kintsugiVm`, `kit/vm/kintsugid`, `plugins/`.
- Ventanas sin pantalla: `SDL_VIDEODRIVER=dummy`, `TRAMA_FRAMES=N`, `TRAMA_CAPTURE=x.png` y
  `TRAMA_INPUT=raton.txt` (formato en Trama/`README.md`).
- Fallo conocido: `test_tree` de DataCore no enlaza con GCC (falta `-lm`).
- Rendimiento: solo con el preset `release`, nunca con ASan, y antes y después en las mismas
  condiciones (con batería va ~1,7× más lento). `tests/rendimiento/medir.sh` da tiempos; `ciclos.sh` e
  `instrucciones.sh`, instrucciones, que no dependen de la batería; `tamano.sh`, el tamaño de los
  binarios (medirlo si entra una biblioteca).
- Reorganizar el compilador sin cambiar lo que emite: `tests/compiler/same_bytecode.py VIEJO NUEVO`.
- Si se guarda un `KValue` en C, probar también con `KINTSUGI_COLLECT_EVERY=100` (recolector de ciclos a cada momento).
- Fuzzing: preset `fuzz`, `tests/fuzz/README.md`. Rutas rotas en la documentación: `tests/docs/links.sh`.
- Ver un `.pz` en el navegador: `tests/web/serve.sh app.pz`.
- Instalar todo en el sistema (solo si se pide): `./install.sh [--dry-run]`.

**Dónde va una prueba**: si usa una sola biblioteca, junto a ella (`kit/vm/tests`, Trama/`tests`...); si usa
la VM, el cliente o varios módulos, en `tests/`. Las de `tests/lenguaje/*.pz` se comparan con su `.esperado`.

## Dónde está lo que no se adivina por el nombre

| Área | Código |
|---|---|
| Compilador | `Interpreter/src/`: `parsers/` es solo la gramática; lo que se emite, en `compiler/`; `Sugar.c` traduce antes de compilar (`{a}`, `?.`, `switch`) |
| VM | `kit/vm/src/engine/`: `executor.c` es el bucle y `slow_paths.c` lo poco frecuente; JIT en `kit/vm/src/jit/` |
| Directivas `!#` | `kit/vm/src/directives.c`, el lector que comparten compilador, demonio y cliente |
| Demonio | `kit/vm/src/demonio/`; `protocolo.c` tiene la tabla de órdenes y quién puede usar cada una |
| Lo que se hace con root | `kit/vm/src/instalador*.c` (`kintsugi-installer`, sin la biblioteca de la VM) |
| Otros equipos | cliente TLS en `kit/vm/src/remoto/`; la pasarela, en KintsugiGateway |
| `kintsugictl` | lanzador en C en `ctl/src/`; las órdenes, en `ctl/*.pz`, que van dentro del binario. Las de los complementos (`web`, `gateway`, `theme`) y las plantillas de `init` las pone cada uno: `order` y `template` en su `.plugin` |
| Módulos de `!# import` | `lib/` (`.pz`, también dentro del binario) |
| Plugins propios | `kit/vm/plugins/` |

Planes y lo que queda de cada uno: `docs/implementation/`. No empezar uno sin que se pida.

## Si cambias X, revisa Y

- **Directiva `!#`** → `preprocessorCheckDirective` (`Preprocessor.c`) o `Interpreter/src/modules/`, y
  `DIRECTIVES` en `directives.c`; si falta ahí, se rechazan los scripts que la lleven.
- **Gramática** → el parser se regenera solo; `docs/lenguaje.md`, y avisar de que la extensión de VS Code la sigue aparte.
- **Algo que se ve (lenguaje o Trama)** → su página en Guía/`pages/`; `TramaGuide_pages` (en Trama) ejecuta sus ejemplos.
- **Executor u opcodes** → medir antes y después, también con `KINTSUGI_JIT=off`; pruebas
  `jit_diferencial` y `jit_casos`. Un opcode nuevo va además en `decode` de `kit/vm/src/jit/jit.c` (si no, su bucle
  no se compila), en `instruction` de `kit/vm/src/verify.c` (si no, el `.kbc` no carga) y en las VM web y de Android.
- **Método de `methods.c`** → las VM web y de Android tienen que seguirlo.
- **Formato del bytecode** → subir `BYTECODE_VERSION` en `bytecode.h` y en KintsugiWed/`vm/src/kbc.js`. No cambiar
  `OP_PUSH_OBJ`, `OP_STORE_VAR` ni la forma de los valores: con ellos se guardan los datos de los módulos del
  demonio. Los scripts y apps instalados se instalan otra vez, **sin `remove`**, que borra sus datos.
- **SDK** (`kintsugi_sdk.h` y lo que incluye) → lo público no cambia de forma, lo nuevo se añade. Si algo cambia o
  se quita, subir `KINTSUGI_PLUGIN_API_VERSION` y decirlo en `docs/vm/SDK.md`. Cabecera nueva, en
  `KINTSUGI_SDK_VM_HEADERS`. Compilar y probar KintsugiPlugins, Trama y Karakuri.
- **Plugin nuevo** → fuera de Kintsugi (`kintsugictl init --plugin`), salvo que sea parte del lenguaje o use el
  interior de la VM. Uno propio: documentarlo en `docs/vm/`, y en `PLUGIN_MODULES`
  (`Interpreter/src/modules/plugins.c`) si hay que importarlo.
- **Algo que Kintsugi deba saber de un plugin** → una clave de su `.plugin` o un símbolo del SDK, nunca su nombre en el código.
- **Módulo nuevo en `lib/`** → `lib/README.md`, su prueba, `docs/lenguaje.md` y la guía.
- **Orden del demonio** → `ORDENES` en `protocolo.c` y `ctl/daemon.pz` (sus opciones, en `OPTIONS`). Las respuestas exactas están en
  `tests/demonio/checks/protocol.txt`: si el cambio es a propósito, `protocol.py ... --update` y leer el diff. Si
  vale desde otro equipo, también `kit/vm/src/remoto/`; de él dependen la pasarela, la VM web y VS Code.
- **`kintsugi-installer gateway-...`** → su orden, `gateway.pz` de KintsugiGateway (`GatewayOrder` y `GatewayReal`), y kitSettings.
- **TLS o emparejar** → `tls_fuerte` está en `kit/vm/src/remoto/remoto.c` y en `KintsugiGateway/src/canal.c`: se cambian
  a la vez, o los equipos no conectan. Hace falta OpenSSL 3.5.
- **Lo que se dicen el servidor web y un módulo** (`ctl/module.pz`) → `host/src/modules.c` y `serve/lib/modules.pz` de
  KintsugiServer; pruebas `ModuleFolders`, `ServerModules` y `ServerSite`. Los dos se instalan a la vez.
- **`ctl/template/`** → regenerar `examples/project/` con `kintsugictl init project --module` (prueba `ProyectoInit`). La de ventana es de Trama (`bindings/kintsugi/template/`).
- **Parser de `.trama`** → regenerar `Trama/src/markup_parser.c` con lemon.
- **Capas de Trama** (`trama_layer.h`, `trama_window.h`) → lo nuevo, al final; compilar y probar Karakuri.
- **Tipo de `<input>`** → `Trama/src/input_type.c`, sus pruebas, Trama/`README.md`, `docs/ai-guide.md`, la guía y la VM web.
