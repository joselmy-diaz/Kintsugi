# El servidor web escrito en Kintsugi

Decidido el 2026-12-26. Hoy el servidor es C (`KintsugiServer/host/src`, unas 3.500 líneas). Pasa a ser un
programa `.pz` con lo que de verdad necesita C en librerías que sirven a cualquier programa.

Estado (2026-12-28): fases 1 a 3 hechas, y la recarga al guardar, con los plugins `watch` y `http.open`/`http.send`. El de C y
el nuevo contestan lo mismo a las 485 peticiones de `Serve_compare`. Falta la fase 4, los sitios, y antes de ella
decidir quién dibuja el primer HTML de una página sin Node (hoy no lo hace ninguno de los dos). Dónde está cada
proyecto: `CLAUDE.md`.

## Fases

1. Lo nativo: servidor en el plugin `http`, plugin `process`, y lo que falta en `fs`.
2. El servidor nuevo en `KintsugiServer/serve/`, **al lado** del de C: abre partinIde instalado
   (sesiones, páginas, apps y módulos). Se compara y se mide con el de C.
3. Las opciones que falten de la línea de órdenes y `/_control` (`kintsugictl server link`, Kintsugi Settings).
4. Los sitios (`site.pz`, `host/src/site.c`).
5. **Solo después de comprobar lo anterior y con el visto bueno del usuario:** borrar `host/src`, instalar
   el nuevo como `kintsugi-server` y decidir `websocket` (sigue apagado).

Mientras tanto el de C no se toca: es la referencia. Sus pruebas se pasan también contra el nuevo.

## Contrato de las piezas

Nombres, textos y claves en inglés; comentarios en español. Un argumento mal escrito: `null` y un mensaje
(`LOG_ERROR`) que diga cuál. Lo que falla por fuera (red, archivo, proceso) no es un `❌`: se devuelve.

### `http` (KintsugiPlugins/http): servidor

```js
!# import "http"
http.serve({host: "127.0.0.1", port: 8090, max_head: 16384, max_body: 33554432, on_start: s => {...}}, async_handler);
```

- `http.serve(options, handler)` no vuelve hasta `http.stop()` o SIGINT/SIGTERM/SIGHUP; devuelve `true`, o
  `{error}` si no pudo escuchar. `port: 0`, uno libre. `on_start({port, host})` se llama una vez, ya escuchando.
- Cada petición es una **tarea** (`vm_call_task`): si `handler` llega a un `await`, se atienden las demás.
  El script va siempre en su hilo; leer y mandar por los sockets, en hilos del plugin. Un cliente lento o que
  no manda nada no para a nadie. Un error en `handler`: 500, y el servidor sigue.
- `handler(r)`: `r = {id, method, path, query, headers, address, length}`. `path` ya sin `%XX` (mal escrito,
  o con `\0`: 400 sin llamar a `handler`); `query`, el texto tras `?` sin tocar; `headers`, en minúsculas. Repetidas
  `host`, `origin`, `cookie`, `authorization`, `content-length`, `content-type`: 400.
- `await http.body(r)`: el texto, o `null` y ya contestado (411, 413 por `max_body`, 400). Solo se lee si se pide.
- `http.respond(r, {status: 200, headers: {}, body: ""})`: una vez por petición (`false` si ya se contestó o se fue).
  Un valor de cabecera con `\r` o `\n` se rechaza. Un arreglo como valor: la cabecera repetida (`Set-Cookie`).
- `http.send_file(r, path, {root, headers, status})`: lo manda el plugin, sin pasar por la VM. `root`: la ruta
  real tiene que estar dentro (enlaces seguidos) y sin partes que empiecen por `.`; si no, `false` sin contestar
  (`handler` decide el 404). Pone `Content-Type` por la extensión y `ETag`; `If-None-Match` igual: 304. HEAD: sin cuerpo.
- Si `handler` acaba sin contestar: 500. Una petición por conexión (`Connection: close`), como el de C.
- `http.token(bytes)`: al azar del sistema, en base64url sin `=`. `http.same(a, b)`: comparar en tiempo constante.
- `http.unescape(text, plus)` y `http.escape(text)` (`%XX`), `http.html(text)` (escapa para HTML).

### `process` (KintsugiPlugins/process): otros programas, sin bloquear

```js
!# import "process"
var r = await process.run(["kintsugictl", "check", "a.pz"], {cwd, env: {NO_COLOR: "1"}, drop: ["X"], input: "", timeout: 30});
// {ok, code, signal, output, errors, error}: sin shell; error si no arrancó o pasó el plazo
var p = process.start(["kintsugictl", "module", "serve", path, "--mark", mark], {env, errors: "inherit"});
var line = await process.ask(p, text, {mark: mark, timeout: 30});
```

- `process.ask(p, text, {mark, timeout})`: manda `text` y un salto (`text` null: solo espera) y da la siguiente
  línea que empieza por `mark`, sin la marca. Las demás líneas van a stderr. Varias a la vez se ponen en cola, en
  orden. `null` si acabó o pasó el plazo (y entonces el proceso se mata: su respuesta ya no se sabría de quién es).
- `process.alive(p)`, `await process.stop(p)` (cierra su entrada, espera 1 s, SIGKILL; da `{code, signal}`), `process.close(p)`.
- Al terminar el script no queda ninguno vivo ni zombi. Descriptores con `O_CLOEXEC`. Líneas de hasta 128 MB.

### `fs` (Kintsugi): lo que faltaba

- `fs.info(path)`: `{size, modified, dir, link, mode}` o `null`. `modified`: texto con segundos y nanosegundos
  (`"1798261036.123456789"`), para comparar versiones sin perder precisión; `link`: es un enlace simbólico.
- `fs.real(path)`: la ruta sin enlaces, o `null`. `fs.rename(from, to)`: atómico, `true`/`false`.
- `fs.temp_dir(prefix)`: una carpeta nueva y privada (0700) en `$TMPDIR` o `/tmp`.
- `fs.write(path, value, {mode: 384})`: con esos permisos desde que se crea (0600), nunca un momento más abierto.
- `fs.remove_all(path)`: una carpeta entera sin seguir enlaces.

### El servidor: `KintsugiServer/serve/`

| Archivo | Qué | De |
|---|---|---|
| `main.pz` | Opciones, arranque, lo que imprime, el `handler` y el orden de las comprobaciones | `main.c`, `pages_answer` |
| `lib/programs.pz` | Programas y apps instaladas, compilar, versión de una app | `apps.c` |
| `lib/modules.pz` | Los módulos: buscarlos, permisos, llamarlos | `modules.c` |
| `lib/sessions.pz` | Clave, cookie, caducidad, permisos, `/_control`, el archivo del control | `sessions.c` |
| `lib/pages.pz` | El HTML: portada, página de un programa, errores, falta permiso | `pages.c` |

Interfaces entre ellos (`P`: programa `{name, title, file, dir, url, icon, installed}`):

```js
// sessions.pz
start({gives: {terminal, apps, daemon}, lasts, port, path});   link();   opens(key)   // ¿vale esa clave?
find(cookie_header)          // {id, allow, expires} o null
create(user_agent)           // el valor de Set-Cookie sin atributos: "NAME=VALUE"
control(r)                   // {status, body, stop}; r como en http.serve
publish(); unpublish();
// programs.pz
open(paths, {apps, kintsugictl}); list(); installed(); find(name); find_app(name);
await compile(p)             // {ok, error}; guarda el resultado mientras no cambien sus archivos; dos a la vez, una compilación
code(p, map)                 // la ruta del .kbc (o .kbc.map) o null
version(p)                   // "" si no es una app instalada
// modules.pz
await of(p)                  // [{name, path, accepted, computer, read, write, sources, error}]
missing(list, computer)      // [{title, text...}] lo que hay que permitir, sin HTML
await call(p, name, body, session)   // {status, body}
// pages.pz: dan texto HTML, no contestan
home(session, programs, apps); program(p, modules, {session, version}); message(status, title, text); allow(list)
```

**Seguridad: nada puede ser más flojo que en C.** Cada comprobación de `pages.c`, `sessions.c`, `modules.c` y `main.c`
(`Host`, sesión, `Origin`, `Content-Type`, clave en tiempo constante, cabeceras CSP, rutas) tiene su igual y su prueba.

## Lo que guarda y la portada

- **Portada:** `serve/pages/home.pz`, un programa con Trama que recibe la lista en `args()[0]`
  (`Pages.home`). Si no compila, `Pages.plain_home` da la misma en HTML. Con `ahead`,
  `trama/src/page.js` baja además lo que usan otros programas (terminal, karakuri...).
- **Código de las páginas:** su dirección lleva una marca (`/_web/~MARCA/trama/src/page.js`),
  otra si cambia un archivo: el navegador lo guarda sin volver a preguntar.
- **Al abrir la portada** se compila lo que enseña (`home_page`, como mucho `MAX_WARM`). Sus
  módulos no se pueden llamar hasta que se abre su página.
- **Entre arranques:** `serve/lib/saved.pz` guarda lo compilado y los módulos que conecta en
  `~/.local/share/kintsugi/compiled`.
- **Pruebas:** `serve/tests/run.sh` y, en `serve/tests/compare/`, `compare.js` (con el de C),
  `home.js`, `saved.js`, `lost.js` y `measure.js`.
