# Estructura base de un proyecto de Kintsugi

Cómo organizar un proyecto con scripts `.pz`, interfaces de Trama y, si hace
falta, módulos del demonio.

## Crear un proyecto: `kintsugictl init`

```sh
kintsugictl init mi-proyecto            # crea la carpeta con la estructura base
kintsugictl init mi-proyecto --module   # también modules/notes.pz (datos compartidos en el demonio)
kintsugictl init mi-proyecto --template window   # una app con ventana
kintsugictl init                        # en la carpeta actual

cd mi-proyecto
kintsugictl main.pz                     # ya funciona: una lista en la terminal
```

- Sin `--template`, `main.pz` es un programa de terminal y no hace falta ningún complemento. Las
  demás plantillas las ponen los complementos (`kintsugictl init --help` dice cuáles hay): `window`
  es de Trama, y añade `components/` y `assets/`. Esta guía explica las dos.

- Nunca sobrescribe: si alguno de los archivos ya existe, no crea nada y dice
  cuáles son. Lo demás que haya en la carpeta no se toca.
- El título de la app (`data/config.json` y `README.md`) es el nombre de la
  carpeta.
- Los archivos generados están en inglés, como todo lo que ve quien usa
  Kintsugi.
- [`examples/project/`](../examples/project/) es exactamente lo que crea
  `kintsugictl init project --module`. La prueba `ProyectoInit` lo comprueba
  y ejecuta la plantilla. Lo que genera `init` está en
  [`ctl/template/`](../ctl/template/) (va dentro de
  `kintsugictl`; `{{title}}` es el nombre de la carpeta y las líneas con
  `{{module}}`/`{{no-module}}` delante solo van con `--module` o sin él).
  Si lo cambias, regenera la plantilla:
  `rm -r examples/project && kintsugictl init examples/project --module`.

## La estructura

```
mi-proyecto/
├── project.pz            # nombre, icono y archivos de la app; !# connect y !# permission para todos los .pz
├── main.pz               # punto de entrada (una app con ventana, o un script)
├── lib/                  # funciones de ayuda               → !# import "./lib/format.pz" in fmt
│   └── format.pz
├── components/           # componentes de Trama              → !# import "./components/cards.pz" in ui
│   └── cards.pz
├── modules/              # módulos del demonio (datos compartidos) → !# connect "./modules/notes.pz" in notes
│   └── notes.pz
├── pages/                # opcional: documentos .trama (<outlet src="pages/x.trama">)
├── assets/               # imágenes, SVG, video               → <image src="assets/logo.svg"/>
│   └── logo.svg
├── data/                 # JSON y textos                       → !# charget "./data/config.json" in config, fs.read(...)
│   └── config.json
├── tools/                # scripts de terminal (sin ventana)
│   └── list_data.pz
├── README.md             # cómo se ejecuta y qué va en cada carpeta
└── .gitignore            # *.kbc
```

Todas las rutas que escribes en un `.pz` son relativas **a ese archivo**
(`!# import`, `!# include`, `!# connect "./x.pz"`, `!# charget`, `<image src>`
y `fs.*`), así que el proyecto funciona lo ejecutes desde donde lo ejecutes.
La excepción es la opción `theme` de `trama.window`, que es relativa a la
carpeta actual (sin ella se usa `TRAMA_THEME` o `~/.config/trama/theme.conf`).

## Qué va en cada sitio

### `main.pz`: el punto de entrada

El de la plantilla `window`:

```js
!# app                                     // al instalarlo, se abre con kintsugictl run main
!# import "./lib/format.pz" in fmt
!# import "./components/cards.pz" in ui
!# charget "./data/config.json" in config
!# import "trama"

// El estado de la ventana: variables globales de main.pz.
var tasks = config.tasks.map(text => ({text: text, done: false}));
function toggle(i) { tasks[i].done = !tasks[i].done; }

function Task({task, i}) {                 // un componente recibe sus props
    return <row p-3 gap-3 rounded-lg items-center h-auto
                background={task.done ? "secondary" : "canvas"}
                onClick={() => toggle(i)}>  // el closure recuerda su i
        <text text-base>{fmt.numbered(i, task.text)}</text>
    </row>;
}

function App() {
    var done = tasks.filter(t => t.done).length;
    return <ui p-6 gap-4>
        <ui.Card title={fmt.progress(done, tasks.length)}>
            {tasks.map((task, i) => <Task task={task} i={i}/>)}
        </ui.Card>
    </ui>;
}
trama.window(App, {title: config.title, width: 480, height: 420});
```

- Los estilos se escriben como en Tailwind CSS, atributos sin valor
  (`p-6` es un relleno de 24, `bg-surface`, `rounded-lg`...), y los colores
  son nombres del tema: la app sigue el tema de quien la usa
  (`kintsugictl theme set light`; las ventanas abiertas cambian al momento).

- El estado que dibuja la ventana va en **variables globales de `main.pz`**:
  `bind={x}` y `trama.watch("x", f)` solo ven las del programa principal, no
  las de un archivo importado.
- `!# app` solo importa al instalar: sin instalar, `kintsugictl main.pz` lo
  ejecuta igual.

### `lib/` y `components/`: archivos para `!# import`

```js
// lib/format.pz
!# export numbered, progress               // solo esto se ve desde fuera
function numbered(i, text) { return (i + 1) + ". " + text; }
function progress(done, total) {
    var percent = total == 0 ? 0 : done * 100 / total;
    return done + " of " + total + " done (" + percent.toFixed(0) + " %)";
}
```

- Cada archivo tiene su propio espacio de nombres: `fmt.progress` no choca
  con un `progress` de `main.pz`.
- `!# export` dice lo que el archivo ofrece; lo demás queda privado
  (`fmt.helper_interno` es un error al compilar).
- Las variables de un archivo importado solo cambian con sus funciones:
  `fmt.x` se lee (siempre el valor actual), `fmt.x = v` es un error.
- Un componente se usa con el nombre del import delante: `<ui.Card/>`.

### `modules/`: datos compartidos en el demonio

Solo si varios programas deben ver **los mismos datos** (o deben sobrevivir a
un reinicio); `init --module` la crea. Si no, usa `lib/` y `!# import`.

```js
// modules/notes.pz
!# module
!# export notes, add, remove
var notes = [];
function add(text) { notes.push(text.trim()); return true; }
function remove(i) { notes = notes.filter((note, j) => j != i); }
```

```js
// project.pz (o en cada .pz que lo use)
!# connect "./modules/notes.pz" in notes
```

- `kintsugictl install main.pz` instala también los módulos conectados por
  ruta (los de `project.pz` incluidos).
- `notes.notes` pide una copia al demonio en cada uso: guárdala en una
  variable dentro de un bucle.
- Sin instalar el módulo, `kintsugictl main.pz` da un error que dice cómo
  instalarlo.

### `project.pz`

Solo admite `!# name`, `!# icon`, `!# files`, `!# dev`, `!# connect` y `!# permission`,
y vale para todos los `.pz` de su carpeta y de las de debajo. `!# connect` y
`!# permission` van aquí cuando varios scripts conectan el mismo módulo o
piden los mismos permisos. `kintsugictl -d main.pz` muestra qué `project.pz`
se aplicó.

#### El nombre y el icono en el menú de aplicaciones

```js
// project.pz
!# name "My notes"
!# icon "./assets/logo.svg"
```

Al instalar una app (`!# app`), `kintsugictl install` la añade al menú de
aplicaciones del escritorio; `kintsugictl remove` la quita.

- El icono es un `.svg` o un `.png` (mejor cuadrado, de 256 píxeles o más),
  con la ruta relativa a `project.pz`. Si no existe, la app no se instala.
- El icono se copia: al cambiarlo hay que volver a instalar la app.
- Sin `!# name` se usa el nombre con el que se instala (`my-app` es «My app»),
  y sin `!# icon`, el icono de un programa cualquiera del tema del escritorio.
- El escritorio pone el mismo icono a sus ventanas, salvo que la app dé su
  propia `class` en `trama.window`.
- Una app sin `trama` se abre desde el menú en una terminal.
- La entrada es de quien instala (`~/.local/share/applications`). Si
  kintsugictl corre como root, de todos (`/usr/local/share/applications`):
  hay que quitarla también como root.
- Si el proyecto tiene varias apps, comparten el nombre y el icono.

#### Los archivos de la app instalada

```js
// project.pz
!# files "./assets", "./themes"
```

Al instalar solo se guarda el código (con lo que importa e incluye). Lo que
la app abre **al ejecutar** (`<image src>`, `fs.*`, temas, páginas `.trama`)
se declara con `!# files`: archivos o carpetas del proyecto, relativos a
`project.pz`. Sin eso, la app instalada no los encuentra.

- Se copian a `~/.local/share/kintsugi/apps/NOMBRE/`, y las rutas relativas de
  la app instalada empiezan ahí: funciona aunque muevas el proyecto.
- De una carpeta no se copia lo oculto (`.git`...).
- Reinstalar o quitar la app borra esa copia, con lo que la app haya escrito
  en ella: los datos de quien la usa van en otra carpeta (`~/.config`...).
- No van firmados como el código: quien usa la app puede cambiarlos. No
  pongas ahí scripts que una app con permisos vaya a ejecutar.

#### En desarrollo: saber si lo instalado se quedó viejo

```js
// project.pz
!# dev "ask"
```

Con `!# dev`, al instalar se guarda el hash de cada archivo del programa, y
`kintsugictl run`, `start` y `reload` los comparan con los de tu carpeta. Si algo cambió:

| Modo | Qué hace |
|---|---|
| `"ask"` (o `!# dev` solo) | Dice qué archivos cambiaron y pregunta si lo reinstala. Sin terminal (desde el menú) solo avisa |
| `"reinstall"` | Lo reinstala sin preguntar y lo abre |
| `"warn"` | Solo avisa, con la orden para reinstalarlo |

- Cuentan el `.pz`, lo que importa e incluye, los `!# charget`, `project.pz`,
  lo de `!# files` y los módulos conectados por ruta. De los módulos solo se
  reinstala el que cambió. Guardar un archivo sin cambiarlo no cuenta.
- Hay que instalar una vez con `!# dev` puesto; para desactivarlo, quítalo y
  vuelve a instalar.
- Reinstalar pide la contraseña, como siempre. Si el cambio pide otros
  permisos, se pregunta también con `"reinstall"`.
- Si el código nuevo tiene errores o no se autoriza, se abre lo que ya estaba
  instalado.
- Lo que el demonio arranca solo (al encender el equipo) no se compara.
- Los hashes están en `~/.local/share/kintsugi/dev/NOMBRE.json`.

### `tools/`: scripts de terminal

Scripts sin ventana para tareas del proyecto (listar datos, convertir
archivos...). Como las rutas son relativas al script, desde `tools/` los
datos están en `../data`:

```js
!# import "fs"
var files = fs.list("../data").filter(e => !e.dir);
files.forEach(e => console.log(e.name, e.size, "bytes"));
```

### `data/`: `!# charget` o `fs`

- `!# charget "./data/config.json" in config` lee el JSON **al compilar**: el
  valor queda dentro del bytecode. Para configuración fija.
- `fs.json("data/config.json")` lo lee **al ejecutar**: ve los cambios del
  archivo y puede escribirlo (`fs.write`). Para datos que cambian.
  Los scripts del demonio no tienen `fs`.

### `pages/`: documentos `.trama`

Opcional (`init` no la crea). Pantallas escritas como documentos `.trama` (sin código) que se
abren con `kintsugictl pages/x.trama` o dentro de otra con
`<outlet src="pages/x.trama"/>`. Ver el `README.md` del proyecto Trama.

## Ejecutar e instalar

```sh
kintsugictl init mi-proyecto        # crear el proyecto (con ventana: --template window)
kintsugictl main.pz                 # ejecutar sin instalar
kintsugictl -d main.pz              # con la información (imports, módulos, project.pz)
kintsugictl tools/list_data.pz      # una herramienta

kintsugictl install main.pz         # instalar (y sus módulos) y añadirla al menú; pide la contraseña
kintsugictl run my-app              # abrir la app instalada (se llama como su !# name)
```

`kintsugictl main.pz` compila y ejecuta sin escribir nada en disco. Para
guardar el bytecode: `kintsugictl -o main.kbc main.pz` (lo guarda y ejecuta)
o `kintsugictl -i main.pz` (solo genera `main.pz.kbc`). Añade `*.kbc` a
`.gitignore`.

## Tres clases de script instalado

| Clase | Directiva | Dónde corre | Para qué |
|---|---|---|---|
| App | `!# app` | En tu sesión (`kintsugictl run`) | Ventanas, archivos (`fs`), lo interactivo. Sin escritorio, `trama.screen` en vez de `trama.window` |
| Módulo | `!# module` + `!# export` | En el demonio | Datos compartidos entre programas |
| Servicio | — | En el demonio | Tareas de fondo que arrancan solas |

Los scripts del demonio corren como el usuario `kintsugi`, sin sesión
gráfica: no abren ventanas ni usan `fs` ni `ffi`. Detalles:
[demonio](implementation/vm-demonio.md) y [módulos](implementation/modulos-vm.md).

## Más

- El lenguaje, `import` frente a `connect`, y archivos: [lenguaje.md](lenguaje.md)
- Trama en los scripts: `bindings/kintsugi/README.md` del proyecto Trama
- Ejemplos más grandes: `Trama/examples/interfaces/board.pz`
  (app + módulo `global.pz`)
