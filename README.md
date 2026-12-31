<div align="center">

# Kintsugi

### Código, interfaz y sistema, unidos con hilo de oro.

Un lenguaje de scripts con su propia máquina virtual, interfaces que se
escriben dentro del código y un demonio que comparte datos entre programas.

[Un vistazo](#un-vistazo) •
[Interfaces](#interfaces-con-trama) •
[Proyectos](#proyectos) •
[Demonio](#el-demonio-módulos-y-apps) •
[Editor](#editor) •
[Instalar](#instalar) •
[La guía](#abrir-la-guía) •
[Estado](#estado) •
[Licencia](#licencia)

</div>

---

El *kintsugi* japonés repara la cerámica rota uniendo las piezas con oro.
Este proyecto une las piezas de un programa con un mismo hilo, **Trama**:
la lógica en `.pz`, la ventana escrita en el mismo archivo y los datos que
varios programas comparten a través del demonio.

## Un vistazo

```js
var tasks = [
    {title: "Write the parser", done: true},
    {title: "Draw the window", done: false},
    {title: "Repair with gold", done: false}
];

var pending = tasks.filter(t => !t.done).map(t => t.title);
console.log(pending.join(", "));          // Draw the window, Repair with gold

function label(prefix) {
    return text => prefix + " " + text.toUpperCase();   // la flecha recuerda prefix
}
console.log(pending.map(label("!")), tasks.length > 2 ? "busy" : "free");
```

Sintaxis parecida a JavaScript: `var`/`let`/`const`, objetos y arreglos,
**funciones flecha y closures**, `c ? a : b`, métodos (`map`, `filter`,
`reduce`, `split`, `toFixed`, `.length`...), `+=` sobre nombres, índices y
campos, y `7 / 4 == 1.75`. Se compila a bytecode y lo ejecuta una VM en C.

## Interfaces con Trama

La interfaz se escribe dentro del script y se vuelve a dibujar sola cuando
cambia el estado. Los estilos se escriben **como en Tailwind CSS**, con
atributos sin valor:

```js
!# import "trama"
var tasks = ["Write the parser", "Draw the window", "Repair with gold"];
var done = [];

function Task({title}) {
    var finished = done.includes(title);
    return <row p-3 gap-3 rounded-lg items-center h-auto
                bg-secondary={finished}
                onClick={() => { done.push(title); }}>
        <rect size-3 rounded-full
              color={finished ? "success" : "border"}/>
        <text text-base text-muted={finished}>{title}</text>
    </row>;
}

function App() {
    return <column p-6 gap-4>
        <text text-2xl>{done.length} of {tasks.length} done</text>
        <column p-4 gap-2 rounded-xl bg-surface border h-auto>
            {tasks.map(t => <Task title={t}/>)}
        </column>
    </column>;
}

trama.window(App, {title: "Kintsugi", width: 460, height: 340});
```

- **Utilidades:** `p-4` (relleno de 16), `gap-2`, `w-full`, `size-10`,
  `bg-primary/50`, `text-lg`, `rounded-xl`, `border`, `items-center`,
  `grid-cols-3`... y los prefijos de tamaño de pantalla `sm:` `md:` `lg:`
  `xl:` `2xl:`. Con `bg-primary={cond}` la utilidad se aplica solo si la
  condición es verdadera. Un atributo escrito (`padding="10"`) siempre gana.
- **Componentes con props** como en React: `<Task title="..."/>`, con
  `children`.
- **Temas por capas:** el de Trama, el que pide la app
  (`{theme: "nord"}`) y el de quien la usa, que siempre gana. Trae 9 temas
  (dracula, nord, tokyo-night, catppuccin, solarized, light...). El texto
  se ajusta solo al fondo que tiene detrás, así que se lee con cualquier
  tema.

  ```bash
  kintsugictl theme                   # tu tema y los disponibles
  kintsugictl theme set light         # las ventanas abiertas cambian al momento
  kintsugictl theme set primary "#ff8800"
  ```

- **Sin escritorio:** `trama.screen(App)` dibuja a pantalla completa con
  KMS/DRM desde una consola de texto, con su propio puntero para ratón y
  touchpad.
- **Más allá de los scripts:** documentos `.trama` sueltos (sin la VM).
  Imágenes, SVG y `<video>` (con FFmpeg).
- **En el navegador, sin cambiar el programa:** lo sirve `kintsugictl web`
  ([`docs/web.md`](docs/web.md)), de KintsugiWed; con módulos, cuentas o un sitio, `kintsugictl server`, de KintsugiServer.

- **Trama es un plugin:** el cliente no la lleva dentro. Se abre
  (`libtrama.so`, con SDL, ThorVG y FFmpeg) solo cuando hace falta una
  ventana, así que todo lo demás arranca sin esas bibliotecas. Se
  puede cambiar por otra versión o compilación, como cualquier plugin:

  ```bash
  kintsugictl plugin trama                       # la que se usa y las instaladas
  kintsugictl plugin use trama trama-lite        # plugins/libtrama-lite.so
  kintsugictl plugin use trama ~/dev/libtrama.so # o una ruta
  kintsugictl plugin remove trama-lite           # borra uno instalado (pide la contraseña)
  kintsugictl --use trama=trama-lite app.pz      # solo esta vez (o KINTSUGI_USE)
  ```

Trama es un proyecto aparte; sus guías son `README.md` (el lenguaje) y
`bindings/kintsugi/README.md` (en los scripts) de su carpeta.

## Proyectos

```bash
kintsugictl init my-app --module            # un programa de terminal
kintsugictl init my-app --template window   # una app con ventana (la añade Trama)
```

Crea un proyecto listo para ejecutar: el programa (`main.pz`), funciones de
ayuda (`lib/`), un módulo del demonio (`modules/`), datos (`data/`) y scripts de
terminal (`tools/`); con ventana, también componentes (`components/`) e imágenes
(`assets/`). Para repartir el código en varios archivos:

```js
!# import "./lib/format.pz" in fmt         // su propio espacio: fmt.progress(...)
!# import "./components/cards.pz" in ui    // y sus componentes: <ui.Card/>
!# charget "./data/config.json" in config  // un JSON cargado al compilar
!# connect "./modules/notes.pz" in notes   // un módulo vivo en el demonio
```

La plantilla de terminal está en [`examples/project/`](examples/project/) y se
explica en [docs/proyecto.md](docs/proyecto.md).

## El demonio: módulos y apps

`kintsugid` es un servicio (un ejecutable aparte) que ejecuta scripts instalados y
reparte datos entre programas. Cada script instalado lleva un **token
firmado** (Ed25519) con los permisos que declaró, y polkit pide la
contraseña al instalarlo.

| Clase | Directiva | Dónde corre | Cómo se usa |
|---|---|---|---|
| Servicio | — | En el demonio | Arranca solo; `status`, `logs`, `stop`... |
| Módulo | `!# module` + `!# export` | En el demonio | Otros lo usan con `!# connect` |
| App | `!# app` | En tu sesión | `kintsugictl run NAME` |

```js
// modules/notes.pz: sus datos solo cambian con sus funciones
!# module
!# export notes, add
var notes = [];
function add(text) { notes.push(text.trim()); return true; }
```

```js
// cualquier otro programa
!# connect "./modules/notes.pz" in notes
notes.add("Buy gold");
console.log(notes.notes);      // los mismos datos para todos, guardados entre reinicios
```

Se administra con `kintsugictl` (`kintsugictl status`, `install`,
`permissions`...; todas con `kintsugictl daemon --help`). Esas órdenes están
escritas en Kintsugi ([`ctl/daemon.pz`](ctl/daemon.pz)) y van dentro del
binario:

```bash
kintsugictl install main.pz    # instala la app y los módulos que conecta
kintsugictl run main           # la abre con los permisos de su token
kintsugictl status --live      # scripts, módulos y apps en vivo
kintsugictl logs notes -f      # la salida de un script
kintsugictl permissions        # qué puede hacer cada uno
```

Un script sin instalar corre igual: pide sus permisos solo para esa
ejecución, y sin el demonio `daemon.*` da null. Diseño:
[demonio](docs/implementation/vm-demonio.md) ·
[módulos](docs/implementation/modulos-vm.md).

## Editor

La extensión de VS Code (colores para `.pz` y `.trama`, autocompletado y
un panel con el demonio) es un proyecto aparte, igual que la VM web y la
de Android.

## Más herramientas

| | |
|---|---|
| **Shell** | `kintsugictl` sin argumentos: cada línea se ejecuta al momento (`.help`, `.vars`, `.load`) |
| **El cliente** | `kintsugictl` es un lanzador en C y [`ctl/ctl.pz`](ctl/ctl.pz), que va dentro del binario: sus opciones, `init` y la ayuda están escritas en Kintsugi |
| **Archivos** | `fs.read`, `fs.json`, `fs.list`, `fs.write`... con rutas relativas al script ([FS](docs/vm/FS.md)) |
| **Bibliotecas C** | `ffi.func(ffi.open("libm.so.6"), "pow", "double", ["double", "double"])`, sin escribir un plugin ([FFI](docs/vm/FFI.md)) |
| **Depurar** | Puntos de parada, paso a paso y valores desde un editor: `kintsugictl debug` ([Depurar](docs/vm/DEBUG.md)) |
| **La VM por dentro** | `vm.info()`, `vm.modules()`, `vm.state()` ([VM API](docs/vm/VM_API.md)) |

## Instalar

Funciona en **Linux**. Se instala en `/usr/local`, con el demonio como servicio (systemd o dinit).

### 1. Los paquetes

En Arch o Artix:

```bash
sudo pacman -S --needed git cmake ninja make clang llvm lemon pkgconf openssl libedit libffi dbus polkit \
    sdl2-compat ffmpeg curl sqlite libjpeg-turbo libpng libwebp ttf-dejavu
```

En Debian 13:

```bash
sudo apt install git cmake ninja-build make clang libclang-rt-dev llvm lemon pkg-config libssl-dev libedit-dev libffi-dev \
    libdbus-1-dev polkitd libsdl2-dev libavformat-dev libavcodec-dev libswscale-dev libswresample-dev \
    libcurl4-openssl-dev libsqlite3-dev libjpeg-dev libpng-dev libwebp-dev fonts-dejavu-core
```

Hace falta **OpenSSL 3.5** o posterior: Ubuntu 24.04 trae la 3.0 y no vale. `openssl version` dice cuál tienes.

### 2. El código

Kintsugi en una carpeta y, al lado, `KintsugiProjects` con los demás. Trama abre las ventanas, y sin ella la guía no
funciona:

```bash
mkdir kintsugi && cd kintsugi
git clone --recursive https://github.com/joselmy-diaz/Kintsugi.git
mkdir KintsugiProjects
for p in KintsugiPlugins Trama Karakuri KintsugiGuide; do
    git clone https://github.com/joselmy-diaz/$p.git KintsugiProjects/$p
done
cd Kintsugi
```

`--recursive` trae también DataCore. Si se te olvidó: `git submodule update --init --recursive`.

### 3. Instalar

```bash
./install.sh --dry-run   # lo compila todo y dice qué cambiaría, sin tocar el sistema
./install.sh             # lo instala
```

Se ejecuta con tu usuario, no con `sudo`: pide la contraseña al final, solo para copiar los archivos. La primera vez
tarda unos minutos y necesita internet, porque Trama descarga ThorVG si no está instalado. Avisa de los proyectos
que no encuentra y sigue sin ellos.

### 4. Arrancar el demonio

Solo hace falta para instalar apps y compartir datos entre programas. La guía funciona sin él.

```bash
sudo systemctl enable --now kintsugi   # con systemd
sudo dinitctl enable kintsugi          # con dinit
kintsugictl status
```

### 5. Comprobarlo

```bash
kintsugictl init my-app && kintsugictl my-app/main.pz
```

Para actualizar todo más adelante: `./install.sh --pull`.

## Abrir la guía

La guía enseña el lenguaje y Trama en una ventana. Cada ejemplo se puede cambiar y ejecutar en la misma página. Está en
español. Desde la carpeta de Kintsugi:

```bash
kintsugictl ../KintsugiProjects/KintsugiGuide/main.pz                    # por donde ibas
kintsugictl ../KintsugiProjects/KintsugiGuide/main.pz -- neural          # en un apartado de Kintsugi
kintsugictl ../KintsugiProjects/KintsugiGuide/main.pz -- trama/colors    # en uno de Trama
```

Para tenerla en el menú de aplicaciones, con el demonio en marcha:

```bash
kintsugictl install ../KintsugiProjects/KintsugiGuide/main.pz
kintsugictl run kintsugi-guide
```

Si algo no va:

| Qué pasa | Qué hacer |
|---|---|
| `Could NOT find OpenSSL` al compilar | Tu OpenSSL es anterior a la 3.5 |
| No se abre ninguna ventana, o falta el módulo `trama` | Falta Trama o SDL2: instala SDL2, comprueba que `KintsugiProjects/Trama` está y repite `./install.sh` |
| `No font found` | Instala DejaVu, o pon en `TRAMA_FONT` la ruta de un `.ttf` |
| Un ejemplo de redes o de juegos no se ejecuta | Faltan KintsugiPlugins (`learn`) o Karakuri |

## Probarlo sin instalar

Todo se queda en las carpetas de compilación. Con los paquetes y el código de los pasos 1 y 2, desde la carpeta de
Kintsugi:

```bash
cmake --preset release && cmake --build --preset release
K=$PWD
for p in KintsugiPlugins Trama Karakuri; do
    (cd ../KintsugiProjects/$p &&
     cmake --preset release -DKintsugi_DIR=$K/out/build/release &&
     cmake --build --preset release && cmake --install out/build/release)
done

out/build/release/kintsugictl ../KintsugiProjects/KintsugiGuide/main.pz
```

## Compilar para desarrollar

| Preset | Para qué |
|---|---|
| `release` | Compilación optimizada; la que se usa para medir |
| `debug-asan` / `debug-tsan` | Desarrollo con AddressSanitizer / ThreadSanitizer y pruebas |
| `system` | La que usa `install.sh`: en `/usr/local`, con el servicio del demonio |

```bash
# Las dos suites deben pasar antes de dar algo por terminado (necesitan Python 3)
cmake --preset debug-asan && cmake --build --preset debug-asan && ctest --preset debug-asan
cmake --preset debug-tsan && cmake --build --preset debug-tsan && ctest --preset debug-tsan
```

## Estado

Experimental y personal: el lenguaje y el bytecode todavía cambian.

- **Pruebas:** 83 en `ctest`, todas pasan con ASan y con TSan.
- **Velocidad:** con los programas de `tests/rendimiento/`, la VM tarda en
  conjunto lo mismo que Python (992 ms frente a ~1019 ms, en release).
- **En camino:**
  - el [JIT](docs/implementation/jit.md), por fases (hechas la 0 y la 1);
  - la [VM en el initramfs](docs/implementation/initramfs.md): una pantalla
    de carga de Trama que pide la contraseña del disco al arrancar.
- **Fallo conocido:** la prueba `test_tree` de DataCore no enlaza con GCC
  (falta `-lm`).

```
Interpreter/      escáner, gramática Lemon y compilador a bytecode
ctl/              kintsugictl: el lanzador en C y la shell (src/, include/), ctl.pz (opciones, init, ayuda), daemon.pz (install, status, permissions...)
                  y la plantilla de init: van dentro de kintsugictl; cómo se construye, en kintsugictl.cmake
lib/              la biblioteca de Kintsugi (!# import "time"...)
kit/vm/           VM, plugins, el demonio kintsugid y su instalador
kit/DataCore/     valores y estructuras de datos (submódulo)
examples/         lenguaje, estrés y la plantilla de proyecto
docs/             guías y diseño
```

Trama (interfaces), Karakuri (juegos 2D) y KintsugiPlugins (`terminal`, `dbus` y
`http`) son proyectos aparte, que compilan sus plugins con el [SDK](docs/vm/SDK.md) de Kintsugi. Sin ellos Kintsugi funciona
igual, pero no abre ventanas ni documentos `.trama`. Cada uno añade sus órdenes a `kintsugictl` al
instalarse (`theme`, `web`, `gateway`...): no hay otro programa que aprender. `install.sh` los instala;
`kintsugictl init --plugin` crea uno nuevo.

## Documentación

La guía completa es una app escrita en Kintsugi y Trama: [cómo abrirla](#abrir-la-guía). También se puede leer aquí:

[El lenguaje](docs/lenguaje.md) ·
[Proyectos](docs/proyecto.md) ·
[Navegador y servidor](docs/web.md) ·
[VM](kit/vm/README.md) ·
[Demonio](docs/implementation/vm-demonio.md) ·
[Módulos](docs/implementation/modulos-vm.md) ·
[Ejemplos](examples/README.md) ·
[Cómo contribuir](CONTRIBUTING.md)

Todo lo que ve el usuario (órdenes, mensajes, API) está en inglés.

## Licencia

| Quién lo usa | Qué necesita |
|---|---|
| Una persona: uso propio, estudio, investigación, proyectos por afición | Nada: es gratis |
| Una escuela, una ONG o una institución pública | Nada: es gratis |
| Una empresa, o cualquier uso comercial | Pedir y pagar una [licencia comercial](COMMERCIAL-LICENSE.md) |

El código se puede leer, cambiar y compartir con esas condiciones: [PolyForm Noncommercial 1.0.0](LICENSE). Para una
licencia comercial: joselmydiaz31@gmail.com.

---

Creado por Joselmy Díaz.
