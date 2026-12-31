# Plugin admin

Administrar el demonio (`kintsugid`) desde un script. Lo usan las órdenes del
demonio de `kintsugictl` (`ctl/daemon.pz`), que son su único cliente
previsto. Código: `kit/vm/plugins/admin.c` y `admin_pair.c` (conectarse con un código).

```js
!# import "admin"
var r = admin.request("status");
if (!r.ok) { console.stderr(r.error); exit(r.unavailable ? 2 : 1); }
for (s in r.scripts) { console.log(s.name, s.state); }
```

**No vale en el demonio:** cada función, llamada desde un script del
demonio, se niega y da null. Es para la sesión de quien administra.

## Funciones

| Función | Qué hace |
|---|---|
| `request(line, {timeout})` | Manda una orden del protocolo del demonio (`status`, `logs NAME N`, `permissions`, `reload NAME`, `stop`, `start`, `shutdown -`, `memory`, `memory_get NAME [VAR]`, `memory_set NAME VAR JSON`...) y da la respuesta JSON ya leída. Si no se puede: `{ok: false, error, unavailable}` (`unavailable`: el demonio no está). Reutiliza la conexión. |
| `follow(name)` | Muestra el registro de un script en vivo (`logs -f`), con colores para `[ERROR]` y `[WARN]`, hasta que el demonio cierre. |
| `agent(on)` | Arranca (o para) el agente de polkit en esta terminal, para que el demonio pueda pedir la contraseña aquí. |
| `installer(args, {pz, kbc, input, output, root})` | Ejecuta el ayudante con root (`kintsugi-installer`, con pkexec salvo en modo prueba o como root). `args`: `["install", NAME, PERM, SCOPE...]`, `["remove", NAME]`, `["permissions", NAME, ...]`, `["remote-add", NAME, SECONDS, PERM, SCOPE..., "group", GROUP...]`, `["remote-remove", NAME]`, `["access-permissions", SERIAL, NAME, PERM, SCOPE...]`, `["access-groups", SERIAL, NAME, GROUP...]`, `["access-enable", SERIAL, NAME]`, `["access-disable", SERIAL, NAME]`, `["access-group", SERIAL, GROUP, PERM, SCOPE...]`, `["access-group-remove", SERIAL, GROUP]` (las listas se dan enteras; `SERIAL`, como texto, es la de `access()`, y si ya cambió no se hace), `["plugin-remove", NAME]`, `["access-users", SERIAL, "on"]`, `["access-user-add", SERIAL, NAME, FULL_NAME]`, `["access-user-password", SERIAL, NAME]`, `["access-user-lock", SERIAL, NAME]`, `["access-user-unlock", SERIAL, NAME]`, `["access-user-admin", SERIAL, NAME, "on"]`, `["access-user-remove", SERIAL, NAME]`, `["gateway-setup", "--restart-daemon"]`, `["gateway-renew", "same-key"]` (o `"new-key"`), `["gateway-off"]` y `["gateway-status"]` (una línea de JSON). Con `pz` y `kbc` le pasa el paquete por la entrada; `input`, un texto suyo: la contraseña de `access-user-add` y `access-user-password`, en una línea. Da `{code, test, output}` (`output` solo si se pidió). `root: false`: sin pkexec, para `gateway-status`, que no lo necesita. Los códigos 126 y 127 son "no se autorizó" fuera del modo prueba. |
| `installed_permissions(name)` | Los permisos `[{permission, scope}]` del token de un script instalado, o null si no está instalado. |
| `permission(perm, scope, remote = false)` | Comprueba un permiso: `{ok, error, permission, description}`. Con `remote`, para otro equipo: valen `admin` y `terminal.open`, y no `memory.*`. |
| `pair_code()` | Un código al azar (`getrandom`, 80 bits) para `pair-open`: `XXXX-XXXX-XXXX-XXXX`. |
| `valid_name(name)`, `reserved_name(name)` | Si un nombre de script vale y si está reservado. |
| `file_hash(path)` | El SHA-256 de un archivo en hexadecimal, o null si no se puede leer. Lo usa `ctl/changes.pz` (`!# dev`). |
| `directives(path)` | Lo que el demonio lee en un `.pz` (`kit/vm/src/directives.c`): `{app, module, unknown}` (`unknown`: la primera directiva que no conoce, o `""`), o null si no se puede leer. |
| `paths()` | `{data, scripts, remote, plugins, program, test, root}`: las carpetas del demonio, la de los plugins instalados, la ruta de este kintsugictl, si está en modo prueba (`KINTSUGI_DATA`) y si se ejecuta como root. |
| `remote_tokens()` | Los equipos con un token remoto: `[{name, permissions, own, groups, enabled, expires, serial, created, by}]` (nunca el token). `permissions`: todo lo que puede; `own`: solo su lista; `groups`: los nombres de sus grupos. Quien no está en `access.json` sale encendido, sin grupos y con lo firmado en su token. |
| `access()` | Los grupos y la serie de `access.json`: `{serial, remote_admin, remote_users, terminal, name, name_chosen, groups: [{name, permissions}], shares: [{folder, write, hidden}]}` (`serial` 0 si no hay archivo; `terminal`, la cuenta de las terminales de otros equipos, o `""`), o null si no se puede leer. `name`, cómo se llama este equipo (`name_chosen` false: el de host). Quién está conectado lo da `request("people")`, y lo que se hizo, `request("audit N")` (`docs/implementation/vm-demonio.md`, «Qué puede cada equipo»). Lo usa `ctl/access.pz`. |
| `users()` | Las cuentas de Linux de las personas de este equipo: `[{name, full_name, admin, ordinary, locked}]`, o null si `access.json` no se puede leer. `admin`: está en `wheel` o `sudo`; `ordinary`: sus grupos no dan nada especial, y se puede cambiar desde otro equipo; `locked`: se apagó desde Kintsugi. Lo usa `ctl/users.pz`. |
| `remote_check(url, token, ca)` | Prueba un token remoto contra una pasarela: `{ok, error, answer, certificate_expires}`. `ca`: el único certificado del que se fía (un `.pem`); sin él, `KINTSUGI_REMOTE_CA` o los del sistema. |
| `pair(url, {prompt})` | Lee un código de la entrada (sin eco en una terminal) y se empareja con la pasarela de `url` (solo `wss://`): `{ok, error, name, computer, token, certificate, expires}` (`name`, el del token; `computer`, cómo se llama ese equipo). Lo usa `ctl/connect.pz`. |
| `nearby(seconds)` | Los equipos de esta red que se pueden emparejar ahora: `{ok, error, computers: [{name, id, addresses, port, requests}]}` (`requests`: enseña un código si se le pide). Puede contestar cualquiera. Lo usa `ctl/remote_search.pz`. |
| `pair_request(url, name)` | Pide a ese equipo que enseñe un código en su pantalla; `name`, quién lo pide: `{ok, error, seconds}`. El código no viene en la respuesta. |
| `remote_saved(name)` | Qué conexión hay guardada con ese nombre: `{ok, error, exists, url}` (`url` null si no se puede leer; `ok: false` si el nombre no vale). |
| `remote_save(name, {url, token, certificate, expires})` | Guarda una conexión, o la reemplaza: `{ok, error, ca}` (`ca`: la ruta de su certificado). |
| `remote_renew(name)` | Pide a ese equipo que renueve su certificado con la misma clave, también si caducó: `{ok, error, expires}`. Allí hace falta el permiso `admin`. Lo usa `ctl/remote_renew.pz`. |
| `remote_terminal(name)` | Abre una terminal de ese equipo en la de este programa, hasta que acabe su shell: `{ok, error, exit}`. Allí hace falta el permiso `terminal.open`. Lo usa `ctl/remote_terminal.pz`. |
| `run_app(name, args, folder)` | Reemplaza el proceso por `kintsugictl --app NAME -- args` (`KINTSUGI_CLI` o el propio ejecutable). `folder`: donde empiezan sus rutas relativas (`KINTSUGI_APP_DIR`). Solo vuelve si falla. |

## Conectarse con un código

`kintsugictl remote connect HOST` (`ctl/connect.pz`) consigue el token y el certificado de otra
máquina con el código que da allí `kintsugictl remote pair`. Las cuentas están en
`kit/vm/src/remoto/emparejar.h`:

- El código no se manda: cada lado demuestra que lo conoce con un HMAC atado a la huella del
  certificado que ve el cliente. Con otro certificado en medio no coincide, y no se guarda nada.
- Es la única conexión que no comprueba quién firma el certificado. `remoto.c` solo deja salir por ella
  `pair NONCE PROOF`, y se para antes si el certificado no es para esa dirección (el código no se gasta).
- El código lo lee el plugin y no `console.input`: así no pasa por la VM y se borra de la memoria.
- Se guarda en `~/.config/kintsugi/remotes/` (`guardados.h`): `NOMBRE.json` con `{url, token, ca,
  expires}` y `NOMBRE.pem`; carpeta 0700, archivos 0600. `KINTSUGI_REMOTE=NOMBRE` usa los tres e
  ignora `KINTSUGI_REMOTE_TOKEN` y `KINTSUGI_REMOTE_CA`. Si no se puede leer, los `daemon.*` dan null:
  nunca van al demonio de esta máquina.

Prueba: `tests/demonio/checks/connect.py` (`daemon_connect`).

## Modo prueba

Con `KINTSUGI_DATA=DIR` (y `KINTSUGI_SOCKET`, `KINTSUGI_INSTALLER`) todo va
a un demonio de prueba sin tocar el sistema:
`kintsugid --data DIR --test-permissions yes`. Así lo usa
`tests/demonio/run.sh`.
