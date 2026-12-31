# El lenguaje de Kintsugi

Guía de los scripts `.pz`: qué se puede escribir hoy, cómo se reparte un
programa en varios archivos y cómo se leen y listan archivos. Todo lo que
aparece aquí está probado (`tests/lenguaje/`, `tests/import/`, `tests/fs/`);
lo que aún no existe está al final, en "Lo que todavía no hay".

```sh
kintsugictl programa.pz      # compila y ejecuta (solo muestra errores)
kintsugictl -d programa.pz   # también la información: de dónde sale cada nombre, por qué algo dio null...
kintsugictl                  # shell interactiva
```

Estructura recomendada de un proyecto: [proyecto.md](proyecto.md).

## Valores

| Tipo | Ejemplos | Notas |
|---|---|---|
| Número | `3`, `-4.5`, `0.1` | Uno solo para enteros y decimales. `7 / 2 == 3.5`, `8 / 4 == 2` (como JavaScript). También `0xff`, `0b101`, `1e3` y `1_000_000`. Se imprimen sin notación científica. Un entero es exacto hasta 64 bits al sumar, restar, multiplicar e imprimirlo; compararlo, dividirlo con decimales o leerlo con `from_json` lo pasa a decimal, exacto hasta 2^53. En el navegador todos los números son decimales. |
| Texto | `"hola"`, `'hola'` | `+` concatena y convierte: `"n" + 3 == "n3"`, `1 + 2 + "c" == "3c"`. |
| Booleano | `true`, `false` | |
| `null` | `null` | Lo que no tiene valor: una variable sin asignar, un parámetro que falta, un campo que no existe. `console.log` lo imprime vacío. |
| Arreglo | `[1, "a", true]` | Índices desde 0. |
| Objeto | `{nombre: "Ana", "edad": 30}` | Claves con o sin comillas. |
| Función | `function f() {}` | Es un valor: `var g = f; g()`. |

Comentarios: `// línea` y `/* bloque */`.

## Variables

```js
var contador = 0;     // var, let y const se comportan igual hoy
let nombre = "Ana";
const LIMITE = 10;
total = 1;             // fuera de las funciones, asignar sin declarar crea una global
```

Los nombres admiten letras, dígitos y `_` (también al principio: `_c` y `c`
son distintas). Dentro de una función, los parámetros, las variables
declaradas y las que se asignan sin existir antes son locales; para cambiar
una global desde una función, la global debe existir antes (`var contador = 0;`
arriba y `contador += 1;` dentro).

`!# define NOMBRE valor` sustituye el nombre por el valor al compilar.

## Operadores

| | |
|---|---|
| Aritméticos | `+ - * / %` y `-x` |
| Comparación | `== != < <= > >=` (`<` y `>`: números, o dos textos por orden alfabético); `k in o`: clave de un objeto, valor de un arreglo o trozo de un texto |
| Lógicos | `&& || !` (cortocircuito; dan un operando, como JavaScript: `null || "x"` es `"x"`); `a ?? b` solo mira si `a` es `null` |
| Asignación | `= += -= *= /= %=`, también sobre `a[i]` y `o.campo` (el índice se evalúa una vez) |
| Condicional | `c ? a : b` (se puede anidar: `n > 10 ? "a" : n > 5 ? "b" : "c"`) |

`==` compara valores simples: dos arreglos u objetos distintos no son iguales
aunque tengan lo mismo (`[3] == [3]` es `false`), y no convierte tipos
(`"1" == 1` es `false`). Para `!`, son falsos `false`, `null`, `0` y `""`.

## Arreglos y objetos

```js
var a = [10, 20, 30];
a[1] = 99;               // cambia el arreglo en su sitio
a[3] = 40;               // un índice igual a la longitud añade al final
a = a + [50];            // + une arreglos (crea uno nuevo)
var m = [[1, 2], [3, 4]];
m[1][0] = 9;

var p = {nombre: "Ana", sub: {x: 1}};
p.edad = 30;             // añade el campo
p.sub.x += 5;
p["nombre"]              // lo mismo que p.nombre
p.nada == null           // un campo que no existe da null
var q = {[clave]: 1};    // el nombre del campo se calcula
```

Los arreglos y objetos se pasan por referencia: `var b = a; b[0] = 0;`
también cambia `a`, y una función puede cambiar el arreglo que recibe.

La memoria se libera sola, en cuanto nadie usa un valor. Los que se apuntan entre sí
(`child.parent = parent`, o una función guardada en el objeto que usa) los libera cada cierto
tiempo un recolector. En un script instalado en el demonio todavía no: ahí hay que romper el ciclo
(`child.parent = null`) antes de soltarlos.

`a.length` es la longitud de un arreglo y `s.length` la de un texto (en
caracteres: `"año".length == 3`), y `"año"[1]` su letra (`"ñ"`). Un objeto con su propio campo `length` lo
conserva.

### Métodos

Con los nombres de JavaScript. Los que reciben una función la llaman con
`(elemento, índice)`:

```js
var nums = [3, 1, 4];
nums.map(x => x * 2)                 // [6, 2, 8]
nums.filter(x => x > 2)              // [3, 4]
nums.find(x => x > 3)                // 4 (null si no hay)
nums.reduce((suma, x) => suma + x, 0) // 8
tareas.filter(t => t.hecha).length   // cuántas cumplen algo
```

| De | Métodos |
|---|---|
| Arreglos | `map`, `filter`, `find`, `findIndex`, `some`, `every`, `forEach`, `reduce`, `join`, `includes`, `indexOf`, `slice`, `concat`, `sort` (sin función: números y luego textos), `reverse`; cambian el arreglo: `push`, `pop`, `shift`, `unshift`, `sort`, `reverse`, `splice(desde, cuántos, ...nuevos)`; `at(-1)` (el último; null si no hay), `entries()` (`[[0, a], [1, b]]`) |
| Objetos | `keys()`, `values()`, `entries()`, `has(clave)`, `without(clave, ...)` (otro objeto sin esas claves) |
| Textos | `split`, `trim`, `toUpperCase`, `toLowerCase`, `includes`, `startsWith`, `endsWith`, `indexOf`, `slice`, `replace` (la primera), `replaceAll`, `repeat` |
| Números | `toFixed(decimales)` (da un texto: `(7 / 3).toFixed(2) == "2.33"`) |

Se pueden encadenar tras una llamada, un índice o un literal:
`tareas.filter(f).map(g)`, `datos().lista[0]`, `"a,b".split(",")`,
`(x * 100).toFixed(0)`. En un objeto, `o.nombre(...)` llama a su campo, como
siempre.

## Control

```js
if (n > 5) { ... } else if (n > 2) { ... } else { ... }

while (i < 10) { i += 1; }

for (var i = 0; i < 10; i = i + 1) { ... }   // for de C; cualquiera de las tres partes puede faltar
for (x in [1, 2, 3]) { ... }                 // valores de un arreglo
for (k in {a: 1, b: 2}) { ... }              // claves de un objeto
for (c in "año") { ... }                     // letras de un texto
for (k, v in {a: 1}) { ... }                 // clave y valor (en un arreglo, índice y valor)
for i in 5 { ... }                           // 0, 1, 2, 3, 4 (los paréntesis son opcionales)
```

`break` y `continue` valen en todos los bucles (y solo afectan al más
interno). Contar los elementos de un arreglo, o los que cumplen algo:

```js
lista.length
lista.filter(x => x > 2).length
```

### Errores: try, catch y throw

```js
try {
    var datos = cargar(ruta);
    if (!datos.has("nombre")) throw "falta el nombre";
} catch (e) {
    console.log(e.message, e.file, e.line);
}
```

- `catch` recibe un objeto: `message`, `file`, `line`, `function` y `trace`
  (las funciones que se estaban llamando). El nombre se puede omitir:
  `catch { ... }`.
- Captura lo que se lanza con `throw`, los errores de la VM (un índice fuera del
  arreglo, dividir por cero, demasiadas llamadas) y los de las funciones
  nativas. Lo que ya devuelve `null` (`fs.read` de un archivo que no existe)
  lo sigue devolviendo.
- `throw "texto"` (o un número) deja lo lanzado en `e.value`; `throw {message:
  "...", code: 7}` llega tal cual. En un `catch`, `throw e;` lo vuelve a lanzar.
- Un `throw` sin `catch` acaba lo que se ejecuta y el proceso termina con 1. Un
  error de la VM sin `catch` se escribe y el programa sigue, como siempre. Los
  dos dicen desde dónde se llamó.
- Lo que llama un plugin más tarde (un `onclick`, una tarea) no ve el `try` que
  había al crearlo: pon uno dentro. Las funciones de `map`, `forEach`... sí.
- No hay `finally`: lo que vaya siempre, después del `catch`.

## Funciones

```js
function suma(a, b) {
    return a + b;
}
suma(2, 3);
suma(2);              // b vale null
function todos(primero, ...resto) { return resto; }   // resto: siempre un arreglo

// Parámetro desestructurado, con valores por defecto (como en React)
function Tarjeta({titulo, tam = 12}) {
    return titulo + "/" + tam;
}
Tarjeta({titulo: "hola"});    // "hola/12"
```

- Se pueden llamar antes de su definición y pasar como valor.
- Recursión sin problema (`fact(n - 1)`), hasta 5000 llamadas anidadas.

### Funciones flecha y anónimas

```js
var doble = x => x * 2;               // un parámetro
var suma = (a, b) => a + b;           // varios; devuelve la expresión
var nada = () => 0;
var signo = n => {                    // con bloque: return explícito
    if (n < 0) { return "-"; }
    return "+";
};
var resta = function (a, b) { return a - b; };
var nombre = ({titulo, tam = 12}) => titulo + "/" + tam;
var par = (a, b) => ({a: a, b: b});   // un objeto, entre paréntesis
```

Una flecha con bloque no es una expresión: para asignar, usa llaves
(`onclick={() => { filtro = "todas"; }}`).

### Closures

Una función escrita dentro de otra (flecha, anónima o `function f() {...}`)
ve los parámetros y variables de las de fuera declarados antes que ella:

```js
function sumador(k) { return x => x + k; }
sumador(5)(1);                         // 6

function Fila({tarea, indice}) {
    return <button onclick={() => global.alternar(indice)}>{tarea.titulo}</button>;
}
```

- Si una función de dentro **cambia** la variable, es la misma para las dos:
  `var n = 0; return () => { n += 1; return n; };` cuenta. Si ninguna la
  cambia, la función se queda con el valor que tenía al crearse.
- En un bucle, cada flecha recuerda la vuelta en que se creó
  (`for (i in 3) { fs.push(() => i); }` da 0, 1 y 2).
- Fuera de las funciones las variables son globales: una flecha del nivel
  superior lee su valor actual al llamarse, no una copia.
- Una función anidada con nombre puede llamarse a sí misma (recursión).
- Un objeto con `__call` (lo crea un plugin, p. ej. `ffi.func`) se llama
  como una función.

## Directivas `!#`

Se escriben al principio de una línea y se resuelven al compilar.

| Directiva | Qué hace |
|---|---|
| `!# include "f.pz"` | Pega el archivo aquí (sus nombres quedan globales). |
| `!# import "f.pz" in nombre` | Carga el archivo con su propio espacio: `nombre.x`, `nombre.f()`. |
| `!# connect "módulo" in nombre` | Usa un módulo: uno instalado en el demonio (datos compartidos) o la parte de esta app que corre donde están los datos ([web.md](web.md)). |
| `!# charget "./datos.json" in variable` | Carga un JSON al compilar (ruta relativa al script). JSON de verdad: sin comentarios ni comas al final. |
| `!# define NOMBRE valor` | Constante de compilación. |
| `!# permission state.read "home.*"` | Permiso del plugin `daemon` ([demonio](implementation/vm-demonio.md)). |
| `!# module`, `!# export a, f`, `!# app` | Clase del script al instalarlo (ver [proyecto.md](proyecto.md)). |
| `!# export f for users` | En un módulo de una app, quién puede llamarla: `for everyone` o `for users`, quien ha entrado con `accounts` ([web.md](web.md)). |

Una directiva que no existe es un error y el programa no se compila; tampoco se
instala. Las de `project.pz` (`!# name`, `!# icon`, `!# files`, `!# dev`) solo
valen allí.

## Varios archivos: include, import y connect

Las tres se escriben parecido, pero hacen cosas distintas:

| | `!# include "f.pz"` | `!# import "f.pz" in lib` | `!# connect "f" in g` |
|---|---|---|---|
| Qué es | Pegar el texto | Una copia privada con su espacio de nombres | Un servicio compartido en el demonio |
| Dónde corre | En tu programa | En tu programa | En la VM del módulo, en el demonio |
| Nombres | Globales (pueden chocar) | `lib.x`, `lib.f()` | `g.x`, `g.f()` |
| `lib.x` | — | Siempre el valor actual | Una copia (viaja como JSON) |
| `lib.x = v` | — | Error: solo con sus funciones | Error: solo con sus funciones |
| Qué se ve | Todo | Lo de su `!# export` (o todo si no tiene) | Lo de su `!# export` |
| Coste de `lib.x` | — | Ninguno (se resuelve al compilar) | Una petición al demonio |
| Si falta | Aviso y sigue | Aviso y `lib.x` da null | Sin instalar: error. Instalado en el demonio: aviso y null |
| Datos entre programas | No | No: cada programa tiene su copia | Sí: todos ven los mismos |

**¿Cuál uso?**

- Funciones de ayuda, componentes de Trama, constantes → `!# import`.
- Algo que deba ser el mismo para todos los programas (una lista de tareas,
  el estado de la casa) o sobrevivir a reinicios → un módulo con `!# module`
  y `!# connect`.
- `!# include` solo para trocear un archivo grande en partes que se comportan
  como si estuvieran juntas.

### `!# import`

```js
// inventory.pz
!# export items, total, add
var items = [];
var total = 0;
var secret = "no se ve";
function add(name) { items[total] = name; total += 1; return total; }
```

```js
// main.pz
!# import "./inventory.pz" in inv
inv.add("pan");
console.log(inv.total);     // 1: siempre el valor actual
console.log(inv.items);     // [pan]
inv.total = 5;              // ❌ the data of ./inventory.pz only changes through its functions
inv.secret;                 // ❌ ./inventory.pz does not export "secret"
inv.nada;                   // ❌ ./inventory.pz does not define "nada"
var total = 99;             // no choca con inv.total
```

- `inv.x` se reescribe al compilar al nombre oculto de la variable del
  archivo, así que siempre da el valor actual y no cuesta nada al ejecutar.
- Lo mismo pasa con las etiquetas de Trama: `<ui.Tarjeta/>`.
- `inv` solo, como valor (`var c = inv;`), es un objeto con lo que el archivo
  exporta: sus funciones sirven, pero sus variables son las del momento del
  import. Para leer variables usa siempre `inv.x`.
- Cada archivo se carga una sola vez aunque se importe varias veces o con
  varios nombres, y los imports circulares son un error.
- Un archivo con `!# module` es un servicio del demonio: importarlo hace una
  copia (y se avisa). Para usar el instalado, `!# connect`.
- `!# module`, `!# export` y `!# app` del archivo importado no pasan al
  programa que lo importa.
- Si un parámetro de una función se llama igual que un archivo importado, el
  nombre se trata como el archivo: usa otro nombre.

### `!# connect`

```js
!# connect "./global.pz" in global   // por archivo: kintsugictl install instala también global.pz
!# connect "global" in global        // por nombre: el módulo ya instalado
global.tareas                        // copia del valor actual, pedida al demonio
global.agregar("Escribir la guía")   // la función corre dentro del módulo
```

- Cada `global.x` es una petición al demonio: guarda el valor en una variable
  si lo usas en un bucle (`var t = global.tareas;`). Cambiar esa variable solo
  cambia tu copia.
- Sin instalar (`kintsugictl x.pz`), si el demonio está en marcha pero el
  módulo no, es un error que dice cómo instalarlo. Sin demonio, el script
  corre con un aviso y `global.x` da null.
- En un script instalado en el demonio, un módulo que no está da un aviso
  (una vez) y null: los scripts arrancan en cualquier orden.
- Diseño completo: [modulos-vm.md](implementation/modulos-vm.md).

Un módulo con `!# permission files.read`, `files.write` o `computer`, o con `!# export ... for`, no es del
demonio: es la parte de la app que corre donde están los datos. En una ventana va dentro del programa, y en el
navegador se le llama por la red. En los dos, un `throw` suyo llega al `catch` de la app, y llamarlo al dibujar o
dentro de `map`, `filter`... es un error al compilar. Todo, con cuentas y un ejemplo: [web.md](web.md).

### `project.pz`

Un `project.pz` en la carpeta del script (o en una de arriba, hasta la que
tiene `.git`) declara `!# connect` y `!# permission` para todos los `.pz` del
proyecto. `kintsugictl -d programa.pz` muestra qué `project.pz` se aplicó y de
dónde viene cada nombre.

## Leer y listar archivos

El plugin `fs` lee, escribe y lista archivos. Las rutas relativas lo son a la
**carpeta del script**, como en `charget`, `!# import` y las imágenes de
Trama: el script encuentra sus archivos lo ejecutes desde donde lo ejecutes.
En la shell, a la carpeta actual.

```js
var texto = fs.read("notas.txt");           // el archivo entero, o null
for (linea in fs.lines("notas.txt")) {      // líneas sin el salto (también \r\n)
    console.log(linea);
}
var config = fs.json("config.json");        // el JSON ya convertido en objeto
console.log(config.nombre);

fs.write("salida.txt", "hola\n");           // reemplaza el archivo; true si se escribió
fs.append("registro.txt", "otra línea\n");  // añade al final
fs.write("datos.json", {a: [1, 2]});        // lo que no es texto se escribe como JSON

if (fs.exists("fotos") && fs.is_dir("fotos")) {
    for (e in fs.list("fotos")) {           // ordenado por nombre, sin ocultos
        if (!e.dir) { console.log(e.name, e.size, "bytes"); }
    }
}
fs.list(".", {hidden: true});               // también los que empiezan por "."
fs.dir();                                   // la carpeta del script
fs.cwd();                                   // la carpeta desde la que se ejecutó
```

| Función | Devuelve |
|---|---|
| `fs.read(path)` | El texto del archivo, o null |
| `fs.lines(path)` | Arreglo de líneas, o null |
| `fs.json(path)` | El valor del JSON, o null |
| `fs.write(path, valor)` | `true`/`false` |
| `fs.append(path, valor)` | `true`/`false` |
| `fs.exists(path)` | `true` si existe (archivo o carpeta) |
| `fs.is_dir(path)` | `true` si es una carpeta |
| `fs.list(dir = ".", {hidden})` | `[{name, path, dir, size}]`, o null si no se puede abrir. `path` va como se escribió (`fotos/a.png`): se puede volver a pasar a `fs` |
| `fs.dir()` | La carpeta del script |
| `fs.cwd()` | La carpeta desde la que se ejecutó |

- Si algo da null, `kintsugictl -d` dice por qué (no existe, sin permiso,
  JSON mal escrito...). Se leen hasta 64 MB por archivo.
- Los scripts instalados en el demonio no pueden usar `fs`: sus permisos no
  cubren archivos. Cada llamada da null y el registro dice por qué.
- Otras formas de leer: `!# charget "./x.json" in datos` lee un JSON **al
  compilar** (los datos quedan dentro del bytecode: cambiar el archivo
  después no cambia el programa ya compilado), y
  `open_file(path)` abre un archivo de forma asíncrona y devuelve un waiter
  ([waiters](waiters.md)).

Guía del plugin: [vm/FS.md](vm/FS.md).

## Funciones de los plugins

| Plugin | Funciones | Guía |
|---|---|---|
| `console` | `log`, `color`, `title`, `separator`, `table`, `json`, `progress`, `timestamp`, `clear`... | Guía: `console` |
| `fs` | Archivos (arriba) | [vm/FS.md](vm/FS.md) |
| `trama` | `window`, `screen` (pantalla completa; sin escritorio, KMS/DRM), `element`, `each`, `watch`, `markup`, `check`... | `bindings/kintsugi/README.md` de Trama (otro proyecto) |
| `daemon` | `read`, `write`, `delete`, `wait`, `scripts`, `modules`, `module_exists`... | [demonio](implementation/vm-demonio.md) |
| `vm` | `info`, `modules`, `functions`, `has`, `state`, `version` | [vm/VM_API.md](vm/VM_API.md) |
| `ffi` | Funciones de bibliotecas C | [vm/FFI.md](vm/FFI.md) |
| globales | `wait`, `check`, `wait_for`, `cancel`, `open_file` | [waiters](waiters.md) |

Los módulos escritos en Kintsugi (`time`, `qr`, `test`, `neural`, `accounts`) están en `lib/README.md`.

`vm.functions("fs")` lista las funciones de un plugin con sus argumentos.

## Interfaces (Trama)

El marcado de Trama se escribe dentro del script y una función que lo
devuelve es un componente:

```js
var counter = 0;
function add() { counter += 1; }
function App() {
    return <column padding="24" gap="8">
        <text size="24">Counter: {counter}</text>
        <button onclick={add}>Add</button>
    </column>;
}
trama.window(App, {title: "Demo"});
```

Los estilos también se escriben como utilidades al estilo de Tailwind CSS,
sin `class` ni valor: `<row p-4 gap-2 bg-surface rounded-lg items-center>`
(`p-4` es `padding="16"`). Con un booleano se aplican o no:
`<button bg-primary={activa}>`. La tabla está en el
`README.md` de Trama.

`theme` en las opciones elige el tema de la app (`{theme: "nord"}`); quien
usa el programa lo cambia con `kintsugictl theme set light` (o
`kintsugictl theme set primary "#ff8800"`) y manda sobre el de la app. Las
ventanas abiertas lo aplican al momento.

Sin escritorio (desde una consola de texto, un kiosco o un instalador),
`trama.screen(App)` muestra la misma vista a pantalla completa y dibuja con
KMS/DRM, sin X ni Wayland (`Ctrl+Q` la cierra).

Guía completa: `bindings/kintsugi/README.md` de Trama.

## Lo que todavía no hay

Para no perder tiempo buscándolo:

| Falta | Mientras tanto |
|---|---|
| `finally` | Ponerlo después del `catch` |
| `typeof`, `class` | `type(x)`; una función que devuelve un objeto |
| `delete o.k` | `o = o.without("k")` |
| `&`, `|`, `<<`... (bits) | `math.bit_and`, `bit_or`, `bit_xor`, `bit_not`, `shift_left`, `shift_right` |
| Patrones dentro de patrones (`var {a: {b}} = x`) | Dos pasos: `var {a} = x; var {b} = a;` |
| `null` dentro de un literal de arreglo (`[1, null]` no lo guarda) | `a.push(null)` |
