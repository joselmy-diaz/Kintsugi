# Navegador y servidor: qué corre dónde

Una app abierta en el navegador corre entera allí. Lo que está donde los datos (archivos,
cuentas, claves) se escribe en un **módulo**, y la app lo llama como a cualquier función.

Lo hacen dos proyectos aparte: KintsugiWed ejecuta el programa en el navegador y tiene un servidor pequeño para probarlo
(`kintsugictl web`), y KintsugiServer es el servidor completo: módulos, sitios, cuentas y apps instaladas (`kintsugictl server`). Todas sus
opciones están en su `README.md` y en `site/README.md`.

## La regla

**Lo que está en la app corre donde está la persona. Lo que está en un módulo de `!# connect`
corre donde están los datos.** Se escribe igual en una ventana, en el navegador y en una web pública.

```text
  navegador                                servidor
  ┌─────────────────────────┐   HTTP   ┌──────────────────────────────┐
  │ app.pz (compilado)      │ ───────> │ notes.pz: solo su !# export  │
  │ VM en JavaScript        │   JSON   │ VM en C, limitada a las      │
  │ Trama dibuja HTML       │ <─────── │ carpetas que aceptaste       │
  └─────────────────────────┘          └──────────────────────────────┘
     lo puede leer cualquiera             solo sale lo que devuelve
```

## Un ejemplo entero, con cuentas

`notes.pz`, donde están los datos:

```js
!# module
!# export user, sign_up, log_in, log_out for everyone
!# export all, add for users
!# permission files.write "./data"
!# import "fs"
!# import "accounts"

function user() { return accounts.user(); }
function sign_up(name, password) { accounts.create(name, password); return accounts.login(name, password); }
function log_in(name, password) { return accounts.login(name, password); }
function log_out() { return accounts.logout(); }

function file() { return "./data/" + accounts.user() + ".json"; }
function all() { return fs.exists(file()) ? fs.json(file()) : []; }
function add(text) {
    if (text.trim() == "") { throw "Write something first"; }
    var notes = all();
    notes.push(text);
    fs.write(file(), notes);
    return notes;
}
```

`app.pz`, donde está la persona:

```js
!# import "trama"
!# connect "./notes.pz" in notes

var state = {list: notes.user() == null ? [] : notes.all(), text: "", error: ""};

function add() {
    try { state.list = notes.add(state.text); state.text = ""; state.error = ""; }
    catch (e) { state.error = e.message; }     // "Write something first", "No connection with the server"...
}
```

El mismo programa, en los tres sitios:

```sh
kintsugictl app.pz                    # en una ventana
kintsugictl module allow notes.pz     # una vez: enseña qué carpetas pide
kintsugictl web app.pz --open            # en el navegador, para ti
kintsugictl server --site site.pz           # una web pública: {public: true, pages: {"/": "app.pz"}}
```

Con el formulario y `site.pz`: `site/notes/` de KintsugiServer.

Con la página abierta, guardar un `.pz` (el programa, lo que importa, un módulo, `site.pz`) o el tema la vuelve a cargar en
la misma dirección. Si no compila, enseña el error hasta que lo arreglas. Un sitio con `public: true` no lo hace, salvo que
lo abras con `--reload`, que es para trabajar en él y no para publicarlo.

## Quién puede llamar

| En el módulo | Quién |
|---|---|
| `!# export log_in for everyone` | Cualquiera |
| `!# export all, add for users` | Quien ha entrado con `accounts`; a los demás les llega el error `Log in first` |
| `!# export all` | Cualquiera, y **un sitio público no arranca** hasta que se diga para quién es |

`for` es para funciones, y se cumple también en una ventana. Lo comprueba quien pone en marcha el
módulo, antes de llamarlo.

`for users` dice que ha entrado, no de quién es cada cosa. **Lo de cada uno se busca siempre con
`accounts.user()`**, nunca con un nombre que llegue de la app.

## `accounts`

Solo se importa en un módulo.

| | |
|---|---|
| `accounts.create(name, password)` | Una cuenta nueva. Error si el nombre está cogido o la contraseña no tiene de 8 a 200 caracteres |
| `accounts.login(name, password)` | `true` si es la suya, y desde ahí `user()` es ese nombre |
| `accounts.logout()` | Cierra la sesión: su clave deja de valer |
| `accounts.user()` | Quién llama, o `null` |

- Un nombre tiene de 1 a 40 letras sin acentos, cifras, `-` o `_`; `Ana` y `ana` son el mismo. Vale tal cual como
  nombre de archivo.
- En el navegador la sesión va en una cookie `HttpOnly`, que el código de la página no puede leer.
  Dura 7 días, también al recargar o al reiniciar el servidor. En una ventana dura lo que el programa.
- Las cuentas están en `~/.local/share/kintsugi/accounts/` y la carpeta de la app, legibles solo por ti, con un
  hash yescrypt por contraseña. **El módulo no puede leer ese archivo**: se lo pide a `kintsugictl module`.
- Tras 5 fallos seguidos, ese nombre espera un minuto. Mientras tanto contesta que no, sin decir por qué.
- Mover la app a otra carpeta la deja sin cuentas: mueve también la suya.
- No hay recuperación de contraseña, segundo factor ni forma de cambiarla.

## Errores

| Qué pasa | Qué llega al `catch` de la app (`e.message`) |
|---|---|
| El módulo hace `throw "texto"` | `texto` (y `throw {...}`, ese objeto) |
| Un fallo del módulo | Su mensaje; en un sitio público, `The server failed`, y el detalle en la terminal del servidor |
| No hay red o el servidor no contesta | `No connection with the server` |

## Reglas

- **Lo que va en la app es público.** Se descarga: sus textos, lo que importa y el JSON de
  `!# charget` se pueden leer. Ahí no va ninguna clave.
- **Ocultar no es proteger.** Un `if` en la app cambia lo que se ve, no lo que se puede pedir. Lo que
  no puede ser se niega en el módulo, y también se comprueba ahí lo que llega (tipo y tamaño).
- **Las variables de un módulo son de todos los visitantes**, y se pierden al reiniciar o al cambiar un `.pz`.
- Una llamada espera sola, sin `await`. No se puede llamar al dibujar ni dentro de `map` o
  `filter`: es un error al compilar. Se llama antes y se guarda en una variable.
- Un módulo atiende una llamada detrás de otra: dos personas que guardan a la vez no se pisan, y una
  lenta hace esperar a las demás.
- Viaja JSON: no pasan funciones. Hasta 32 MB y 30 s por llamada.
- El módulo va en la carpeta de la app: sus rutas (`"./data"`) son de la app en una ventana y del módulo en el navegador.

## Otras formas de repartirlo

| Forma | Dónde corre el programa | Para |
|---|---|---|
| `--site site.pz` | Páginas en el navegador, sus módulos en el servidor | Una web, también pública |
| `kintsugictl web app.pz` | Todo en el navegador | Probar un programa que no necesita el servidor |
| `kintsugictl web app.pz --export folder` | Todo en el navegador, desde un servidor de archivos (GitHub Pages...) | Publicar un programa sin módulos |
| `kintsugictl server app.pz --computer` | En el navegador; sus módulos, en tu máquina | Uso propio: archivos, plugins, cálculo |

Con `--export` la carpeta lleva el programa compilado y los archivos que nombra; `--with PATH` añade
otros. Es pública entera: no pongas claves en el programa.

Con `--computer` quien entra usa los módulos **con tu usuario**: no es para publicar.

En una página no hay terminal ni se puede usar el demonio de otra máquina: `kintsugi-web` no
tiene WebSocket.

`web` es de KintsugiWed (`host/`) y `server`, de KintsugiServer.

El enlace con la clave (`?key=`) que abre la sesión sale al arrancar, y después
con `kintsugictl server link [PUERTO]`, en la misma máquina y con el mismo usuario.
Caduca (12 horas, si no se dice otra cosa); `kintsugictl server link --new` hace uno
nuevo: el de antes deja de valer y las sesiones abiertas siguen.

Sin el enlace se entra con **nombre y contraseña**. La primera vez que se abre el enlace en
un navegador, la página propone elegirlos («Not now» lo deja para otro día); desde
entonces, quien llega sin sesión ve el formulario. También en el equipo:

```sh
kintsugictl server user add ana      # pide la contraseña, de 8 a 200 caracteres
kintsugictl server user list
kintsugictl server user remove ana   # los navegadores que ya entraron siguen: ciérralos en Kintsugi Settings
```

- Quien entra así usa el equipo **con tu usuario**, igual que con el enlace. Las cuentas valen
  para todos tus `kintsugi-server`, menos las webs públicas, que no tienen sesión.
- Desde una página solo se crea la primera, y solo con el enlace: nadie de fuera puede hacerse una.
- Cinco fallos seguidos, de quien sea, cierran el formulario un minuto. El enlace sigue valiendo:
  también sirve si olvidas la contraseña.
- Para salir: «Account», «Log out», en la portada, o la dirección `/_account`.
- No son las cuentas de `accounts`, que son de quien usa tu app.

## `api`: para lo que no es una página de Kintsugi

Otro programa, un aviso de pagos o un formulario sin JavaScript no usan `!# connect`: piden por HTTP a una
función de `api`, en `site.pz`, que corre en el servidor sin límites de carpetas.

```js
!# export site
var site = {
    pages: {"/": "app.pz"},
    api: {"POST /api/paid": request => { save(request.json); return {ok: true}; }}
};
```

No sabe quién ha entrado con `accounts`. Los detalles, en `site/README.md` de KintsugiServer.

## Antes de publicarlo

- **HTTPS, siempre.** `kintsugi-server` habla HTTP y solo escucha en 127.0.0.1.
  Pon `public: true` y `domains: ["example.com"]` en `site`, y delante un proxy
  con HTTPS que conserve `Host`. Con Caddy:

  ```text
  example.com {
      reverse_proxy 127.0.0.1:8090
  }
  ```
- **Limita las peticiones por IP en el proxy.** `kintsugi-server` no lo hace: cualquiera puede crear cuentas sin
  parar o hacer esperar un minuto a otro nombre.
- **No escribas contraseñas** con `console.log`: acaban en el registro.
- Haz copia de `~/.local/share/kintsugi/accounts/` y de los datos del módulo, y pon `data/` en `.gitignore`.
- Nadie de fuera ha revisado todavía la seguridad de todo esto.
