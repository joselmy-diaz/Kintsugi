# La VM como demonio del sistema

Diseño e implementación de `kintsugid`: un servicio que arranca
con el sistema y ejecuta scripts en segundo plano. **Está implementado**
(ver "Dónde está cada cosa"); las pruebas están en `tests/demonio/`.

## Objetivo

- `kintsugid` se queda en marcha en segundo plano, arrancado por el sistema
  de inicio (dinit en Artix; systemd en otras distribuciones).
- Ejecuta los scripts instalados y los recarga solos cuando cambian.
- El cliente lo controla: instalar, quitar y ver el estado de los scripts.
- Guarda un estado global que cualquier script puede usar, instalado o no,
  con permisos que se piden con polkit.
- Los scripts instalados son archivos de root con un token firmado que fija
  qué pueden hacer; de los scripts sin instalar no se guarda nada.
- Se detiene de forma ordenada (SIGTERM) y deja un registro de lo que hace.

## Dónde está cada cosa

| Pieza | Archivos |
|---|---|
| Opciones y ayuda de `kintsugid` | `kit/vm/src/demonio/main.c` |
| Arranque, bucle, señales, bajar a `kintsugi` | `kit/vm/src/demonio/demonio.c`; limitado a sus carpetas, `confinar.c` |
| El socket y sus conexiones | `kit/vm/src/demonio/conexiones.c` |
| Qué se hace con cada línea: la tabla de órdenes, límites y permisos (polkit en hilos) | `kit/vm/src/demonio/protocolo.c` |
| Las órdenes; las de permisos (`request`, `run`, `delegate`, `inherit`); `remote`; emparejar con un código; cómo se responde | `ordenes.c`, `procesos.c`, `remotas.c`, `emparejar.c`, `respuestas.c` (misma carpeta) |
| El usuario de la pasarela (`gateway.conf`) | `kit/vm/src/demonio/pasarela.c` |
| Qué puede cada equipo (`access.json`): leerlo y escribirlo; aplicarlo a las conexiones abiertas | `kit/vm/src/demonio/acceso.c`; `accesos.c` |
| Quién llama a un módulo; el registro de lo que se hizo (`audit.log`) | `kit/vm/src/demonio/quien.c`; `auditoria.c` |
| Lo que un script pide hacer con otro (`daemon.start`, `stop`, `reload`) | `kit/vm/src/demonio/encargos.c` |
| Scripts: comprobar el token, cargar, vigilar, reiniciar | `kit/vm/src/demonio/scripts.c` |
| Lo que comparten los archivos del demonio (`D`), registro por script, series vistas | `estado.c`, `registro.c`, `series.c` |
| Módulos: cola, hilo, datos guardados | `kit/vm/src/demonio/modulos.c` |
| Apps en la pantalla de un equipo sin escritorio | `kit/vm/src/demonio/pantalla.c`; quien las lanza, `kit/vm/src/instalador_pantalla.c` |
| Lo que hace el plugin `daemon` dentro de un script instalado | `kit/vm/src/demonio/puente_scripts.c` |
| Estado global (claves JSON, `wait`) | `kit/vm/src/demonio/estado_global.c` |
| Permisos, SHA-256, archivos atómicos y el cuerpo de los tokens | `kit/vm/src/demonio/token.c` |
| La firma Ed25519 de los tokens (OpenSSL) | `kit/vm/src/demonio/firma.c`; base64, `kit/vm/include/utils/base64.h` |
| Directivas `!#` de un `.pz` instalado | `kit/vm/src/directives.c` |
| polkit por D-Bus (`CheckAuthorization`) | `kit/vm/src/demonio/polkit.c` |
| Rutas del sistema o de prueba (`--data`) | `kit/vm/src/demonio/rutas.c` |
| Cliente del protocolo (lo usan el CLI y el plugin) | `kit/vm/src/demonio/cliente.c` |
| JSON (escribir y leer `KValue`) | `kit/vm/src/utils/json.c` |
| Salida de cada script (`console.log` por VM) | `kit/vm/src/vm_output.c`, `plugins/console.c` |
| Ayudante con root (`kintsugi-installer`) | `kit/vm/src/instalador.c`; no enlaza la biblioteca de la VM (prueba `InstallerLinks`). Lo de la pasarela, en `kit/vm/src/instalador_pasarela.c`; lo de `access.json`, en `instalador_acceso.c` |
| Plugin `daemon` para los scripts | `kit/vm/plugins/daemon.c` |
| `!# permission` al compilar | `Interpreter/src/Preprocessor.c` |
| Órdenes del cliente e interfaz de terminal | `ctl/daemon.pz`, con lo nativo en `kit/vm/plugins/admin.c` |
| Órdenes `kintsugictl access` | `ctl/access.pz` (bajo demanda, con `ctl.access`) |
| Órdenes `kintsugictl users` | `ctl/users.pz` (bajo demanda, con `ctl.users`); con root, `kit/vm/src/instalador_cuentas.c`; la lista, `src/demonio/cuentas.c` |
| Servicios y polkit | `kit/vm/kintsugi.dinit.in`, `kintsugi.service.in`, `org.kintsugi.daemon.policy.in` |

Se sustituyó el `daemon.c` anterior (que nunca llegaba a ejecutar nada).
`kintsugiVm` sin argumentos muestra la ayuda; el modo demonio se pide con
`--daemon`.

## Diseño

### Carpetas

El demonio es un **servicio del sistema** que corre con su propio usuario,
`kintsugi` (sin shell ni contraseña), no con el tuyo ni con root. Así ningún
programa de tu sesión puede tocar sus archivos ni su memoria, y los permisos
protegen de verdad (ver "Estado global y permisos").

| Qué | Ruta | Dueño y permisos |
|---|---|---|
| Scripts instalados | `/var/lib/kintsugi/scripts/*.pz` | `root:root` `0644` (carpeta `0755`) |
| Bytecode compilado | `/var/lib/kintsugi/scripts/*.kbc` | `root:root` `0644` |
| Token de cada script | `/var/lib/kintsugi/scripts/*.token` | `root:root` `0644` |
| Clave privada de firma | `/etc/kintsugi/signing.key` | `root:root` `0600` |
| Clave pública | `/etc/kintsugi/signing.pub` | `root:root` `0644` |
| Qué puede cada equipo | `/var/lib/kintsugi/access.json` | `root:root` `0644` |
| Usuario de la pasarela | `/etc/kintsugi/gateway.conf` | `root:root` `0644` |
| Certificado de la pasarela | `/etc/kintsugi/gateway/cert.pem` | `root:root` `0644` (carpeta `0755`) |
| Su clave | `/etc/kintsugi/gateway/key.pem` | `kintsugi-gateway` `0600` |
| Estado global | `/var/lib/kintsugi/state/` | `kintsugi:kintsugi` `0700` |
| Registro | `/var/log/kintsugi/daemon.log` | `kintsugi:kintsugi` `0640` |
| Qué se hizo y qué se negó | `/var/log/kintsugi/audit.log` (y `audit.log.1`) | `kintsugi:kintsugi` `0640` |
| Socket | `/run/kintsugi/kintsugi.sock` | `kintsugi` `0666` (cualquiera conecta; nada se permite sin permiso) |

El usuario `kintsugi` puede **leer** los scripts y los tokens pero no
cambiarlos: solo root los escribe. Las rutas se pueden cambiar al arrancar
(`--data DIR`) para las pruebas.

### Ciclo de un script

1. `kintsugictl install app.pz` compila el script (si tiene errores, no se
   instala nada), muestra los permisos que pide y pregunta si se conceden;
   con polkit (contraseña de administrador) lanza el ayudante con root, que
   recibe el `.pz` y el `.kbc` por su entrada, los guarda y crea su token
   firmado (ver "Estado global y permisos").
2. El demonio comprueba el token y, si es válido, crea una VM con `createVm`
   y la añade al scheduler. Si no lo es, no lo carga.
3. Si el `.kbc` cambia (reinstalación o recompilación), el demonio detiene esa
   VM, la libera y carga la nueva. Las demás VMs no se tocan.
4. `kintsugictl remove app` (también con polkit) detiene la VM y el ayudante
   borra el script, el bytecode y el token. Si era un módulo, el demonio borra
   también sus datos; con el token no válido no se sabe qué era, así que se
   conservan y lo dicen `remove` y el registro.
5. Si un script termina, su VM se libera; si falla, se anota en el registro
   y se reinicia como mucho 3 veces, esperando 1, 2 y 4 s. Luego queda en
   `error` hasta que se recargue o reinstale.

#### Apps (`!# app` y `kintsugictl run`)

Un script con `!# app` es una **app**: se instala igual (`kintsugictl install
tablero.pz`, con sus permisos y su token), pero el demonio **no la arranca**,
porque no ve tu sesión gráfica. En `status` sale como `▣ app (run)`.

```sh
kintsugictl install Trama/examples/interfaces/board.pz   # una vez (y al cambiarla)
kintsugictl run                                      # lista las apps instaladas
kintsugictl run tablero                              # la abre en tu sesión
```

`run NOMBRE` (`kit/vm/src/demonio/ejecucion.c`):

1. Comprueba que esté instalada y que su `.pz` tenga `!# app` (si no, dice
   que corre en el demonio).
2. Envía `run NOMBRE` al demonio. Este comprueba el token y pregunta a polkit
   con la acción `org.kintsugi.run` (`auth_self`: tu contraseña), salvo que el
   token no tenga permisos.
   Si concede, da al proceso los permisos del token, como a un script sin
   instalar pero sin preguntar uno por uno.
3. Ejecuta el `.kbc` instalado (no recompila el `.pz` del proyecto).

Sin el demonio la app corre igual (aviso y las llamadas a `daemon.*` dan
null). Una app no puede ser también módulo (`!# module`), ni conectarse
como módulo. Sin instalar, `kintsugictl tablero.pz` sigue funcionando: la
directiva no cambia nada.

### Vigilancia de archivos

`inotify` sobre `/var/lib/kintsugi/scripts/` (eventos `IN_CLOSE_WRITE`,
`IN_MOVED_TO`, `IN_MOVED_FROM`, `IN_DELETE`) en el hilo del demonio. Se
reacciona al `.token`, que el ayudante escribe el último. Cada script
instalado tiene su entrada (nombre, VM, reinicios, registro); al cambiar, se
detiene solo su VM y se carga la nueva. SIGHUP vuelve a comprobar todos.

### Conexión, estado e interfaz de terminal

Todo se maneja desde la terminal (sirve igual en local que por SSH), con una
salida clara y agradable de leer.

#### Conexión

- Socket Unix en `/run/kintsugi/kintsugi.sock`. Cualquier programa local
  puede conectarse, pero el demonio sabe quién es cada uno (`SO_PEERCRED`) y
  no le deja hacer nada que no tenga permitido. `KINTSUGI_SOCKET` cambia la
  ruta (para las pruebas).
- El socket es propio del demonio (no usa `kit/Server`, que llama a
  `exit()` si algo falla). Si ya hay otro demonio escuchando en la ruta, no
  arranca.
- El cliente usa `connect()` con un tiempo máximo de 2 s: si el demonio no
  responde, lo dice en vez de quedarse colgado.

#### Protocolo

Una petición por línea y una respuesta en **una línea JSON** (fácil de probar
con `socat - UNIX-CONNECT:/run/kintsugi/kintsugi.sock`):

| Petición | Respuesta |
|---|---|
| `status` | Estado del demonio y de cada script (ver abajo) |
| `logs NAME [N]` | Las últimas N líneas del registro (50 por defecto) |
| `follow NAME` | Deja la conexión abierta y envía cada línea nueva del registro |
| `reload NAME` | `{"ok": true}` o `{"ok": false, "error": "...", "code": "..."}` |
| `stop NAME` | Igual |
| `shutdown` | Detiene el demonio de forma ordenada |
| `start NAME` | Vuelve a arrancar uno detenido. Como `reload`, es un error si no arranca nada: `invalid_token` (con el motivo) o `not_startable` (una app) |
| `hello` | Versión y quién eres (para comprobar la conexión) |
| `read KEY` / `write KEY JSON` / `delete KEY` | Estado global (con permiso); `read` devuelve el valor y su versión |
| `wait KEY VERSION SECONDS` | Responde cuando la clave pasa de esa versión, o al agotar el tiempo (máx. 300 s) |
| `request PERMISSION SCOPE ...` | Un script sin instalar pide permisos para esta ejecución (`-` = sin alcance) |
| `permissions` | Permisos de los instalados y de las conexiones activas |
| `people` | Los equipos conectados por la pasarela: `[{"name","since","connections"}]` |
| `system [summary\|processes\|services]` | Cómo está el equipo (ver «Cómo está el equipo»). Con `system.view` o la acción `org.kintsugi.view` |
| `audit [N]` | Las últimas N entradas de `audit.log` (50 por defecto, 1000 como mucho) |
| `pair-open CODE SECONDS TOKEN` | Abre un código que da ese token una vez (ver «Emparejar con un código») |
| `pair-offer [MODULE [TOKEN]]` | Tokens hechos de antemano para quien pida un código, y el módulo que lo enseña (ver «Que lo pida el otro equipo»); sin nada, cuáles quedan |
| `pair-names` | Cómo dicen llamarse los equipos que pidieron su código: `{"names":{TOKEN: EQUIPO}}` |
| `remote TOKEN`, `pair FP NONCE PROOF`, `pairing`, `pair-request NAME HOST` | Solo de la pasarela y como primera orden de la conexión |

Estas son las principales; todas, con su respuesta exacta y si las puede usar
una conexión remota, están en `tests/demonio/checks/protocol.txt`. Cada línea
se parte una vez (`KPeticion`) y se busca en `ORDENES` (`protocolo.c`): qué
función la ejecuta, qué permiso o acción de polkit necesita y si vale en una
conexión remota. `autorizar` es la única que decide si pasa, y
`kconexion_puede` la única que mira si una conexión tiene un permiso (lo que
`access.json` da a un equipo remoto, root, espacio propio o permisos del proceso). Una orden nueva es una
línea de esa tabla y su función.

Las claves del JSON y los códigos de error (`code`) están en inglés.

Todas las respuestas llevan `"version": 1`; si el cliente y el demonio no
coinciden, el cliente lo avisa. Las respuestas se leen con `json_parse`
(`kit/vm/src/utils/json.c`).

Quién puede pedir qué: `status`, `logs`, `follow`, `permissions`, `people` y `audit` necesitan
la acción de polkit `org.kintsugi.view` (o el permiso `scripts.view`);
`reload`, `stop`, `start` y `shutdown` necesitan `org.kintsugi.control`
(o `scripts.control` sobre ese script, salvo `shutdown`). root puede todo.

#### Qué datos da `status`

```json
{"version": 1, "ok": true, "pid": 4821, "uptime_s": 8040,
 "scripts": [
   {"name": "dashboard", "state": "running", "uptime_s": 8040,
    "restarts": 0, "cpu_ms": 1520, "last_line": "Saved"},
   {"name": "backups", "state": "error", "restarts": 3,
    "error": "line 12: Variable 'path' not found"}]}
```

Estados: `running`, `waiting` (en un waiter), `finished`, `error` y
`stopped` (y `invalid_token`, con su `reason`). Cada script guarda la
hora de inicio, los reinicios, el último error (las líneas `[ERROR]` de su
VM) y un búfer circular con sus últimas 200 líneas. La salida de cada VM se
separa con `vm_write` y un `vm_current()` por hilo. En lugar de la memoria
(que las arenas por hilo no permiten atribuir a una VM) se muestra el tiempo
de CPU que le dio el scheduler (`vm_scheduler_info`). `connections` lista los
scripts sin instalar con permisos temporales.

#### Órdenes del cliente

Subórdenes sin `--`. Una opción que la orden no tiene es un error: no se
ignora, porque con un `--no-permissions` mal escrito se darían los permisos.

| Orden | Qué hace |
|---|---|
| `kintsugictl status` | Tabla con el demonio y todos los scripts |
| `kintsugictl status --live` | La tabla se actualiza cada segundo (como `top`) |
| `kintsugictl logs [name] [-f]` | Registro de un script (o del demonio); `-f` lo sigue en vivo |
| `kintsugictl install app.pz` | Muestra los permisos, pide autorización e instala (ayudante con root) |
| `kintsugictl remove app` | Detiene el script y borra sus archivos (con autorización) |
| `kintsugictl run [app]` | Abre una app instalada (`!# app`) en tu sesión; sin nombre, las lista |
| `kintsugictl reload app` / `stop app` / `start app` | Acciones sobre un script |
| `kintsugictl shutdown` | Detiene el demonio |
| `kintsugictl remote pair NAME --allow ...` | Da acceso a otro equipo con un código (ver «Otros equipos») |
| `kintsugictl remote search` / `remote ask HOST` | Los equipos de la red que se pueden emparejar, y pedir a uno que enseñe un código |
| `kintsugictl remote offer MODULE --allow ...` / `--off` | Que este enseñe un código cuando se lo pidan |
| `kintsugictl access ...` | Qué puede cada equipo emparejado, y los grupos (ver «Qué puede cada equipo») |
| `kintsugictl users ...` | Las cuentas de Linux de este equipo, y dejar que se añadan desde otro (`administrador.md`, «Añadir equipos y cuentas de Linux») |
| `kintsugictl gateway setup` / `renew` / `status` / `off` | La pasarela como servicio (la orden la pone la pasarela al instalarse) |
| `kintsugictl remote renew NAME` | Renueva desde aquí el certificado de otro equipo |
| `--json` (en `status`, `logs` y `permissions`) | La respuesta tal cual, para usarla desde otros scripts |

Si el demonio no está en marcha, `install` deja el script instalado y lo
dice: se ejecutará cuando arranque.

#### Cómo se ve

```
● kintsugi  running · 2 h 14 min · PID 4821 · 3 scripts

  SCRIPT      STATE           UPTIME      RESTARTS    CPU
  dashboard   ● running       2 h 14 min  0           1.52 s
  sensors     ◐ waiting       1 h 02 min  1           80 ms
  backups     ✖ error         —           3           —
              └ line 12: Variable 'path' not found

kintsugictl logs backups   to see what happened
```

- **Colores con significado**: verde ejecutando, amarillo esperando, rojo
  error, gris terminado o detenido. Cada estado lleva además su símbolo
  (`●`, `◐`, `✖`, `○`), así que se entiende también sin colores.
- **Se adapta**: sin colores si la salida no es una terminal (al redirigir a
  un archivo) o si existe la variable `NO_COLOR`; las columnas se ajustan al
  ancho de la terminal (`ioctl TIOCGWINSZ`) y los nombres largos se recortan
  con `…`.
- **Pistas útiles**: debajo de un script con error se ve el error, y al final
  la orden para investigarlo.
- **Modo `--live`**: pantalla aparte (como `top` o `htop`), refresco cada
  segundo sin parpadeo (se reescribe encima, sin borrar la pantalla). Teclas: flechas para
  elegir un script, `r` recargarlo, `d` detenerlo, `l` ver su registro,
  `q` salir. Al salir (también con Ctrl+C o si la terminal cambia de tamaño)
  la terminal queda como estaba.
- **Mensajes amables**, siempre con la orden que lo arregla:
  - Demonio parado: `The daemon is not running. Start it with: sudo dinitctl start kintsugi`
  - Sin permiso sobre el socket: quién es su dueño y qué ruta se intentó.
  - Versiones distintas: el cliente dice qué versión tiene cada uno y que hay que reiniciar el demonio.
- **Códigos de salida**: 0 bien, 1 la orden falló (por ejemplo, el script no
  existe), 2 el demonio no está disponible. Así se puede usar en scripts de
  shell.

El modo `--live` y `status` usan la misma tabla (`ctl/daemon.pz`).

### Estado global y permisos

El demonio guarda un **estado global**: claves con valores (`sensors.temp`,
`home.lights`) que comparten todos los scripts. **Un script no necesita estar
instalado** para usarlo, pero siempre necesita **permiso**, que se pide con
**polkit**. Hay dos clases de programa y se tratan distinto:

| | Script instalado | Script sin instalar |
|---|---|---|
| Dónde corre | Dentro del demonio, como `kintsugi` | En tu sesión, con `kintsugictl app.pz` |
| Sus archivos | De root, en `/var/lib/kintsugi/scripts/` | Donde tú los tengas |
| Sus permisos | En su **token firmado**, para siempre (hasta quitarlos) | Solo en la memoria del demonio, mientras dure esa ejecución |
| Qué se guarda | Script, bytecode y token | **Nada** |
| Autorización | Contraseña de administrador al instalar | Tu contraseña al arrancar el script |

#### Cómo lo usa un script

El script declara al principio los permisos que necesita (como el manifiesto
de una app de móvil), y usa el plugin `daemon`:

```js
!# permission state.read "sensors.*"
!# permission state.write "home.lights"

var t = daemon.read("sensors.temp");
if (t > 30) { daemon.write("home.lights", "off"); }
var next = daemon.wait("sensors.temp", 30);  // hasta que cambie (null a los 30 s)
```

- Usar una clave sin permiso es un error claro, que dice qué línea
  `!# permission` falta.
- Con `scripts.view`: `daemon.scripts()`, `daemon.logs(name, lines)` (`"daemon"` es el
  propio demonio; 200 líneas como mucho) y `daemon.permissions()` (los de los instalados).
- Con `scripts.control` sobre ese script: `daemon.start(name)`, `daemon.stop(name)` y
  `daemon.reload(name)`. Dan `true` si el demonio lo acepta. En un script instalado se deja
  el encargo y lo hace el hilo principal (`demonio/encargos.c`): parar un script espera a que
  nadie lo ejecute, y dos que se pararan el uno al otro se quedarían esperando. Un módulo
  que se para a sí mismo contesta antes. Instalar y cambiar permisos no se puede: es del instalador, con root.
- En un módulo: `daemon.caller()` y `daemon.allowed(permission, target)` (ver «Quién llama a
  un módulo»).
- Además: `daemon.delete(key)`,
  `daemon.namespace()` (el prefijo propio: `<nombre>` o `tmp.<pid>`) y
  `daemon.connected()`.
- Los otros equipos: `daemon.remotes()` da los que este usuario ya emparejó (`kintsugictl remote
  connect`) como `[{name, url, expires, usable}]`, sin la clave, y `daemon.connect(name)` usa uno. Se
  empareja una vez y vale para todos sus programas; ninguno guarda su copia. En un script instalado, no:
  el demonio no lee la carpeta del usuario. `kintsugictl remote check NAME` prueba uno.
- Declarar un permiso no lo concede: solo dice qué se va a pedir.
- El mismo script funciona instalado o sin instalar: el plugin habla con el
  demonio directamente (instalado) o por el socket (sin instalar).

#### Permisos

| Permiso | Qué permite | Alcance |
|---|---|---|
| `state.read` | Leer claves y esperar sus cambios | Patrón de claves: `"sensors.*"`, `"*"` |
| `state.write` | Crear y cambiar claves | Patrón de claves |
| `state.delete` | Borrar claves | Patrón de claves |
| `scripts.view` | Ver el estado, el registro y los permisos de los demás scripts | — |
| `scripts.control` | Arrancar, recargar o detener otros scripts | Nombres de script, o `"*"` |
| `system.view` | Memoria, discos, carga, procesos y servicios del equipo | — |
| `screen.show` | Poner y quitar una app en la pantalla del equipo (`daemon.screen`) | Nombres de app, o `"*"` |
| `terminal.open` | Abrir una terminal desde otro equipo. Un script no lo puede pedir | — |
| `shares.read`, `shares.write` | Ver, o cambiar, lo que hay en una carpeta compartida | Una carpeta absoluta (y lo de dentro), o `"*"`: todas las compartidas |

Por defecto no hay ningún permiso: lo que no está concedido, se niega. Cada
script instalado puede escribir sin pedir permiso en su propio espacio
(`<nombre>.*`); uno sin instalar, en `tmp.<pid>.*`, que se borra cuando
termina.

#### Directivas que no existen

Un `.pz` con una directiva `!#` que no existe (`!# aplication`, o una de una
versión anterior) no se compila ni se instala. Si ya estaba instalado, el
demonio no lo carga: queda en `invalid_token` con el motivo `the daemon does
not know !# X`, porque sin entenderla no se sabe si era una app (que no debe correr en
el demonio) o un módulo. No se borra nada: sus claves y los datos de
`!# export` siguen ahí, y vuelven al corregir el `.pz` y reinstalarlo con el
mismo nombre.

#### Scripts instalados: archivos de root y token firmado

Al instalar, `kintsugictl` lanza con `pkexec` el ayudante
`kintsugi-installer` (acción de polkit `org.kintsugi.install`,
`auth_admin_keep`: pide la contraseña de administrador; en este equipo tu
usuario está en `wheel`, así que es la tuya). El ayudante, con root:

1. Recibe por su entrada el `.pz` y el `.kbc` (que compiló el cliente; como
   mucho 16 MB cada uno), comprueba el nombre (`[a-z0-9_-]`, sin `/` ni `..`)
   y los guarda en `/var/lib/kintsugi/scripts/`, los dos `root:root 0644`.
2. Crea `app.token`: el manifiesto de lo concedido, **firmado con Ed25519**
   con la clave privada `/etc/kintsugi/signing.key` (solo root la lee; se crea
   en la primera instalación):

   Son dos líneas: el cuerpo en JSON y la firma de esos bytes exactos.

   ```
   {"version":1,"name":"dashboard","sha256_pz":"9f2c…","sha256_kbc":"41ab…","permissions":[{"permission":"state.read","scope":"sensors.*"},{"permission":"state.write","scope":"home.lights"}],"installed":"2026-12-11T10:20:00","by":"joselmy","serial":3}
   ed25519:Hq3…
   ```

3. Escribe cada archivo en uno temporal y lo renombra (así nunca hay un
   token a medias); el demonio lo ve con `inotify`.

Al cargar un script, el demonio (que solo tiene la clave **pública**)
comprueba:

- que la firma del token es válida;
- que el SHA-256 del `.pz` y del `.kbc` coincide con el del token, es decir,
  que el token es de **ese** archivo exacto;
- que el número de `serial` no es menor que el último visto para ese nombre
  (un token viejo no vuelve a valer; las series vistas se guardan en
  `state/serials.json`);
- que los archivos son de root y nadie más puede escribirlos.

Si algo falla, el script **no se carga**: aparece en `status` como
`✖ invalid token` con el motivo, y queda en el registro.

Por qué así:

- Solo root puede escribir los archivos instalados: ni tus programas ni el
  propio demonio pueden cambiar un script o darle más permisos.
- La firma no es un secreto: el token se puede leer, pero no se puede
  fabricar ni modificar sin la clave privada, que solo usa el ayudante. Ni
  siquiera un fallo en el demonio permitiría crear tokens.
- Los permisos van dentro del token y no en una lista aparte que se pueda
  editar: cambiarlos es reinstalar (`kintsugictl permissions grant|revoke`
  vuelve a firmar el token, también con polkit).

#### Scripts sin instalar: sin guardar nada

Un script que se ejecuta con `kintsugictl app.pz` y declara `!# permission`:

1. Al empezar, el cliente se conecta al socket y envía **todos** los
   permisos declarados en una sola petición `request` (así se pregunta una vez,
   no a mitad de la ejecución).
2. El demonio identifica el proceso con `SO_PEERCRED` (PID y usuario) y su
   hora de inicio en `/proc/PID/stat`, y lee la ruta del script en
   `/proc/PID/cmdline` (solo para mostrarla en el mensaje).
3. Pregunta a polkit por D-Bus (`CheckAuthorization` de
   `org.freedesktop.PolicyKit1.Authority`) con ese proceso como sujeto
   (`unix-process`) y permitiendo preguntar al usuario. Es el demonio quien
   pregunta, así que el cliente no puede saltarse la comprobación.
4. Si polkit lo autoriza, el permiso queda **solo en la memoria del demonio,
   ligado a esa conexión**. Cuando el script termina o se cierra la conexión,
   se borra junto con su espacio `tmp.<pid>.*`.

**No se guarda su configuración en ningún sitio**: ni en disco ni para la
siguiente vez. Cada ejecución vuelve a preguntar. Por eso las acciones para
scripts sin instalar usan `auth_self` sin `_keep` (polkit tampoco recuerda
la respuesta). El registro anota que hubo una concesión (PID, permiso), pero
nunca se usa para conceder nada.

Como el permiso se da al **proceso** que el usuario ve en el mensaje y no a
un nombre de archivo, otro programa no puede aprovecharlo haciéndose pasar
por el script.

#### Acciones de polkit

`org.kintsugi.daemon.policy` (en `/usr/share/polkit-1/actions/`):

| Acción | Para | Por defecto (`allow_active`) |
|---|---|---|
| `org.kintsugi.install` | Instalar, quitar, cambiar permisos, tokens remotos, qué puede cada equipo y la pasarela (con `pkexec`) | `auth_admin_keep` |
| `org.kintsugi.view` | `status`, `logs`, `permissions`, `people`, `audit` | `yes` |
| `org.kintsugi.control` | `reload`, `stop`, `start`, `shutdown` | `auth_admin_keep` |
| `org.kintsugi.temporary` | Sin instalar: permisos de estado global y `scripts.view` | `auth_self` |
| `org.kintsugi.temporary-admin` | Sin instalar: `scripts.control` | `auth_admin` |
| `org.kintsugi.run` | `kintsugictl run`: una app instalada con los permisos de su token | `auth_self` |

(`auth_self`: tu contraseña; `auth_admin`: la de un administrador;
`_keep`: polkit la recuerda unos minutos. `allow_any` y `allow_inactive`
quedan en `no` salvo para ver: por SSH sin sesión activa solo con reglas
propias.) El mensaje de `temporary` muestra el script y los permisos
(`$(script)`, `$(permissions)`). Las acciones que comprueba el demonio llevan
`org.freedesktop.policykit.owner = unix-user:kintsugi`: sin esa anotación,
polkit no deja a un usuario normal preguntar por otros procesos.

#### Los mensajes, en la terminal

`kintsugictl` arranca `pkttyagent --process <su PID> --fallback` antes de conectarse,
así que polkit pregunta en la misma terminal (también por SSH). Si hay un
agente gráfico de polkit en marcha, puede salir su ventana en su lugar.

Al ejecutar un script sin instalar:

```
🔒 dashboard.pz (~/projects/dashboard.pz, PID 5120) asks for permission to:
     ● Read the global state          sensors.*
     ● Write to the global state      home.lights
   Only for this run; nothing is saved.
   Password for joselmy:
```

Al instalar:

```
📦 Install dashboard.pz

   This script asks for these permissions:
     ● Read the global state          sensors.*
     ● Write to the global state      home.lights
     ● See the other scripts

   They will be saved in its token and stay valid as long as the script does not change.
   The administrator password is needed.

   Grant these permissions and install? [y/N]
```

- Con `N` (o Enter) no se instala nada; `y` (o `s`) acepta.
- `--no-permissions` instala con un token sin permisos (solo su propio espacio).
- Al reinstalar, se muestra lo que cambia: `+ nuevo`, `− retirado`; si no
  cambia nada, no se pregunta por los permisos (sí por la contraseña).
- Si se niega o falla la contraseña, se dice qué pasó y no queda nada a
  medias.

#### Limitar el acceso

- Cada petición se comprueba contra los permisos del token (instalados) o de
  la conexión (sin instalar): permiso y patrón de claves.
- Una petición negada no llega al estado global y devuelve un error que el
  script puede ver, con la orden para arreglarlo:

  ```
  ✖ dashboard has no permission to write "home.door".
    Add  !# permission state.write "home.door"  and install it again.
  ```
- Límites por script para que uno no ahogue al resto: tamaño máximo de un
  valor (64 KB), número máximo de claves propias (1000), peticiones por
  segundo (100) y conexiones a la vez por usuario (16). Al pasarse, se niega
  y se anota en el registro.
- Cada instalación, cambio de permisos, token rechazado y petición negada
  queda en el registro.

#### Órdenes para gestionar permisos

| Orden | Qué hace |
|---|---|
| `kintsugictl permissions` | Instalados (con su token) y conexiones activas sin instalar |
| `kintsugictl permissions dashboard` | Detalle: permisos, quién y cuándo lo instaló, estado del token |
| `kintsugictl permissions grant dashboard state.write "home.*"` | Vuelve a firmar el token con el permiso añadido (polkit) |
| `kintsugictl permissions revoke dashboard [permission]` | Vuelve a firmar el token sin él (polkit) |
| `kintsugictl permissions verify` | Comprueba todos los tokens y dice cuáles no valen y por qué |

```
  SCRIPT       TOKEN        PERMISSIONS
  dashboard    ✔ valid      state.read sensors.* · state.write home.lights
  backups      ✖ invalid    the .kbc does not match the token
  app.pz       ◌ temporary  state.read sensors.*   (PID 5120, until it finishes)
```

La tabla usa el mismo estilo que `status` (colores, símbolos, `--json`).

### Otros equipos: la pasarela y el código

`kintsugi-gateway` (KintsugiGateway) recibe a los otros equipos por TLS y habla con
el demonio por el socket. No tiene permisos propios: su conexión empieza con
`remote TOKEN`, que dice qué equipo es, o con `pair`. Lo que puede ese equipo lo
dice `access.json`.

#### Quién es la pasarela

El demonio solo acepta esas dos órdenes del usuario de la pasarela. Sale de
`--gateway-user` o, si no está, de `/etc/kintsugi/gateway.conf`, que se lee una
vez, al arrancar y antes de bajar de usuario:

```
# comentario
gateway_user = kintsugi-gateway
```

Tiene que ser un archivo normal (no un enlace) de root que nadie más pueda
escribir, con esa única línea y un usuario que exista y no sea root. Si no, el
demonio arranca igual, sin conexiones remotas, y lo dice en su registro
(`Without remote connections: ...`). Con `--data DIR` es `DIR/gateway.conf`, del
usuario que lo arranca.

#### `kintsugictl gateway setup | renew | status | off`

La orden la pone la pasarela (su `gateway.pz`). Dice qué va a hacer y pregunta; lo hace `kintsugi-installer`
con root (`gateway-setup`, `gateway-renew`, `gateway-off`), con la misma acción de polkit:

1. El usuario de sistema `kintsugi-gateway`, sin shell, si falta.
2. Una clave P-384 y un certificado autofirmado de un año, si faltan, con el nombre
   del equipo y sus direcciones (ni la propia ni las de enlace local). No puede
   firmar otros certificados (`CA:FALSE`).
3. `gateway.conf`.
4. El servicio: lo activa y lo arranca. El demonio se reinicia solo si no acepta ya
   a ese usuario, y se avisa antes. La pasarela se para antes que él (un servicio
   antiguo dependía del demonio y no lo dejaba parar); lo que se para se vuelve a arrancar
   aunque algo falle.

`off` desactiva y para el servicio y quita `gateway.conf`; el certificado y los
tokens se quedan. `status` (`gateway-status` del ayudante) no pide root: mira los
archivos y `/proc`. El ayudante ejecuta `useradd` y `dinitctl` o `systemctl` por su ruta,
sin shell y con un entorno propio.

#### Renovar el certificado

Dura un año. Se renueva desde cualquiera de los dos equipos, y nadie tiene que emparejarse
otra vez ni pierde la conexión:

| Dónde | Orden | Hace falta |
|---|---|---|
| En el equipo de la pasarela | `kintsugictl gateway renew` | La contraseña de administrador |
| En otro ya conectado | `kintsugictl remote renew NAME` | El permiso `admin` y, allí, `kintsugictl access admin on` |

- El certificado nuevo lleva **la misma clave** y las direcciones que el equipo tiene ahora. El
  cliente confía en la clave del `.pem` que guardó (`por_clave`, en `remoto.c`), no en ese archivo
  exacto; el nombre o la IP y las fechas se comprueban igual.
- `gateway renew --new-key` cambia también la clave, por si alguien pudo verla: hay que emparejar otra
  vez. Desde otro equipo no se puede.
- La pasarela lo lee con `SIGHUP`, que le manda el sistema de inicio. Si no vale, sigue con el que tenía.
- Un certificado caducado no deja conectar, pero sí renovar: `kremoto_renovar` acepta la fecha pasada
  si la clave es la guardada, manda solo `admin change ["gateway-renew","same-key"]` y se reconecta para
  ver que ya se enseña el nuevo.
- Uno que firmó otra autoridad no se toca: se renueva donde se consiguió.
- Avisan 30 días antes `gateway status`, `remote check NAME` y el registro de la pasarela.

#### Aparatos conectados: `devices.conf`

De fábrica el demonio no puede escribir en `/dev`. Quien instala un plugin que habla con un aparato conectado (la placa de
KintsugiEsp32 por USB) pone `/etc/kintsugi/devices.conf`, de root y con una sola línea:

```
devices = yes
```

Entonces Landlock le deja escribir en los dispositivos que ya existan **y** en los que el usuario `kintsugi` tenga permiso, que lo da una
regla de udev para ese aparato; no crear ni borrar nada en `/dev`. Se lee al arrancar. Un archivo que no valga se dice y no abre nada.

#### Límites y de quién protegen

Tres lugares, cada uno con lo que sabe:

| Quién | De qué protege | Límite |
|---|---|---|
| Pasarela, antes del token | De cualquiera de la red | 64 conexiones sin token; 10 s para TLS, 20 s para la cabecera, 30 s para el token, contados desde que llega; 16 por dirección y 200 en total |
| Pasarela, después | De quien no lee | 30 s por respuesta, 2 MiB de línea; la memoria de una grande se suelta al mandarla |
| Demonio | De un equipo con token | 16 conexiones y 100 órdenes por segundo (2000 a módulos), entre todas las suyas; a quien se le cierra se le esperan 5 s |

Lo que no cubren: un equipo con el permiso `admin` puede casi todo; quien consiga un token lo usa
hasta que se quite (`remote remove`, `access disable`) o caduque, porque los tokens no se renuevan solos;
y quien tenga la clave de root del equipo tiene la de la pasarela. Quien mira la red ve la dirección y
cuánto se habla, no qué.

Para ver qué pasa: `kintsugictl gateway status`, el registro del servicio (`dinitctl catlog
kintsugi-gateway` o `journalctl -u kintsugi-gateway`: quién entra, por qué no, y cuándo caduca) y
`kintsugictl access log`.

#### Emparejar con un código

La conexión es siempre TLS 1.3, con AES-256-GCM o ChaCha20-Poly1305 y un acuerdo de claves
híbrido con ML-KEM (`SecP384r1MLKEM1024` o `X25519MLKEM768`): sin alternativa más débil, así
que los dos lados necesitan OpenSSL 3.5 o posterior. Lo fijan `tls_fuerte` de
`kit/vm/src/remoto/remoto.c` y la de `src/canal.c` (KintsugiGateway): se cambian a la vez.
Las firmas (certificado y tokens) no son poscuánticas.

`kintsugictl remote pair NAME --allow ...` crea el token como `remote add`, pero en
vez de enseñarlo enseña un código de 16 letras (80 bits) y lo abre en el demonio con
`pair-open`. En el otro equipo, `kintsugictl remote connect HOST` pide el código y
recibe el token. El código no viaja: cada lado demuestra que lo sabe.

```
PROOF_C = HMAC-SHA256(código, "kintsugi-pair-1 client\n" FP "\n" NONCE)
PROOF_S = HMAC-SHA256(código, "kintsugi-pair-1 server\n" FP "\n" NONCE "\n" TOKEN)
```

`FP` es la huella SHA-256 del certificado: el cliente usa la del que vio y la
pasarela pone la del suyo en `pair FP NONCE PROOF_C`, así que con alguien en medio no
coinciden y el token no sale. La respuesta es
`{"version":1,"ok":true,"pair":NAME,"token":TOKEN,"proof":PROOF_S,"expires":UNIX,"computer":EQUIPO}` y la
conexión se cierra. Cualquier fallo da el mismo error, de código `pair`.

- Un código vale una vez y como mucho 10 minutos; el demonio lo suelta solo.
- Una prueba mala cuenta para todos los abiertos (no se sabe para cuál era); a la
  quinta, se anula. Lo que está mal escrito no cuenta: no es un intento de adivinar.
- Como mucho 8 abiertos; otro del mismo nombre sustituye al anterior.
- `pair-open` no pide permiso: tener un token firmado, vigente y guardado ya
  demuestra que se creó con la contraseña de administrador. Ni la pasarela ni una
  conexión remota pueden usarla.
- Si el token se quita antes de usar el código, el código deja de valer.
- Los códigos solo están en la memoria del demonio, y se borran al soltarlos. El
  registro dice de qué token son, nunca el código, las pruebas ni el token.

#### Que lo pida el otro equipo

`kintsugictl remote offer MODULE --allow ... [--count 8]` deja que otro equipo pida el código sin que nadie
lo prepare aquí: lo enseña un módulo en la pantalla de este (`demonio/peticiones.c`). Está apagado mientras no se
haga, y pide la contraseña una vez.

- El demonio no puede firmar tokens: los firma entonces el ayudante, `MODULE-1` a `MODULE-N`, y el demonio los
  guarda en `state/pair_requests.json` (0600). Cada equipo que se empareja gasta uno; al acabarse, deja de
  aceptar. `remote offer --off` los revoca, y los ya emparejados siguen.
- La pasarela manda `pair-request NAME HOST` (HOST: la dirección suya por la que llegó la petición). El demonio abre
  un código de 120 s para el siguiente token y llama a `pair_show({name, host, code, seconds, computer})` del módulo, que da
  `true` o `{error}`. Quien pidió recibe `{ok, seconds}`, **nunca el código**: hay que leerlo en la pantalla.
- La llamada lleva los permisos de ese token y `daemon.caller()` es `{kind: "script", name: "daemon"}`: el módulo
  tiene que comprobarlo, porque cualquiera que lo use puede llamar a lo que exporta.
- **Los nombres.** Este equipo se llama como su host, o como diga `kintsugictl access name NAME` (`name` de `access.json`;
  `--auto` vuelve al de host): es lo que se ve al buscarlo, al emparejar y, sin `--name`, con lo que se guarda en el otro. El que
  pidió el código dice el suyo, y se guarda en `state/pair_names.json` (`demonio/nombres.c`), porque su token se llama
  `MODULE-N`: sale en `access list` y es `label` en `daemon.caller()`. Es solo para enseñarlo, nunca para decidir.
- Al usarse, caducar, anularse o quitarse su token, `pair_show(null)`. Solo hay una petición a la vez (error `busy`).
- `pairing` dice a la pasarela si hay algo que emparejar (`open`, `requests`): solo entonces contesta a
  `kintsugictl remote search`, que pregunta por mDNS (`kit/vm/src/remoto/buscar.c`). Lo que se encuentra es solo una
  dirección: cualquiera puede contestar, y quién es lo demuestra el código.

#### Qué puede cada equipo: `access.json`

El token remoto dice **quién es** (nombre, caducidad, serie); `remote add` y `remote pair` lo
firman sin permisos. **Qué puede** está aparte, en `access.json`, que solo escribe
`kintsugi-installer` con root:

```json
{"version": 1, "serial": 7,
 "groups": {"support": [{"permission": "scripts.view", "scope": ""}]},
 "people": {"laptop": {"enabled": true, "groups": ["support"], "permissions": [{"permission": "modules.use", "scope": "*"}]}},
 "changes": [{"serial": 7, "time": "2026-12-27T10:00:00", "by": "ana", "action": "access.groups", "target": "laptop"}]}
```

- Con `admin`, y si se encendió aquí (`kintsugictl access admin on`; `"remote_admin": true`), se cambia también desde otro
  equipo: orden `admin` (`ayudante.c`), detalle en `administrador.md`, «Lo que necesita root». Para añadir desde allí equipos y
  cuentas de Linux hace falta además `kintsugictl users remote on` (`"remote_users": true`).
- `"users_off"`: las cuentas de Linux bloqueadas desde Kintsugi (`kintsugictl users`).
- Cada equipo tiene su lista de permisos y un interruptor (`enabled`), y puede estar en varios
  grupos (16 como mucho), que tienen la suya. Puede la suma, sin repetir, de 64 permisos como mucho. No hay grupos de fábrica.
- Valen todos los permisos menos `memory.*`, que es solo para el propio equipo, y uno más: **`admin`**, sin alcance, que vale
  por todos los demás, también los que se añadan después (`kintsugictl access allow laptop admin`). No salta nada: un módulo
  sigue necesitando los suyos, los archivos siguen siendo los de las carpetas compartidas y las órdenes del socket siguen sin
  valer desde otro equipo. Un script no lo puede pedir.
- **Vale al momento.** El demonio mira en cada orden, y una vez por segundo en las conexiones
  calladas, si el archivo cambió (`kaccesos_version`). Apagar a un equipo cierra sus conexiones
  (`disabled`); quitarle un permiso termina la `wait` que dependía de él.
- Si el archivo no se puede leer o algo no vale, no entra nadie y se cierran las conexiones
  (`access`) hasta que se arregle. Lo dice `daemon.log`.
- Quien no está en el archivo tiene los permisos firmados en su token: así siguen valiendo los
  de antes de que existiera. Con el primer cambio que haga el ayudante, todos pasan al archivo.
- Otro token para el mismo nombre, sin `--allow` ni `--group`, conserva lo que tenía; con ellos,
  lo sustituye. En los dos casos lo deja encendido. `remote remove` lo quita del archivo.
- Una conexión remota sigue sin poder pedir `status`, `stop` y demás órdenes del socket aunque
  tenga `scripts.*`: lo hace a través de un módulo.

| Orden | Qué hace |
|---|---|
| `kintsugictl access list [--json]` | Los equipos (si están conectados, su lista, sus grupos) y los grupos |
| `access allow NAME "PERMISSION SCOPE"...`, `access revoke NAME ...` | Añade o quita de su lista. Lo que viene de un grupo se quita del grupo |
| `access disable NAME`, `access enable NAME` | Apaga o enciende su acceso |
| `access join NAME GROUP`, `access leave NAME GROUP` | Lo mete en un grupo o lo saca |
| `access group GROUP --allow "PERMISSION SCOPE"...`, `access group GROUP --remove` | Crea el grupo o cambia su lista entera; lo quita, también de quien estaba en él |
| `access share FOLDER [--write] [--hidden]`, `access unshare FOLDER` | Comparte una carpeta o deja de hacerlo (ver «Carpetas compartidas») |
| `access log [-n N] [--json]` | Lo último de `audit.log` |

Las órdenes `access-*` del ayudante (al principio de `instalador_acceso.c`) piden la `serial` que
vio quien hace el cambio: si otro lo cambió mientras, no se hace. Así una lista vieja no devuelve
un permiso recién quitado.

#### Quién llama a un módulo

El demonio, y no quien llama, dice al módulo de quién viene cada llamada a una función:

- `daemon.caller()`: `{name, kind}`, con `kind` `"remote"` (el nombre del equipo), `"user"` (el
  usuario de Linux) o `"script"`; `null` si no está atendiendo una llamada. Si un módulo llamó a
  otro, es quien empezó.
- `daemon.allowed(permission, target)`: si pueden el script y todos los que hay detrás de la
  llamada. Vale con cualquier permiso; uno que no existe es un error.

**Cuentan los dos permisos** en lo administrativo, que hoy es `shares.*` (`daemon.files`), `screen.show` (`daemon.screen`), `system.view` (`daemon.system`), `scripts.view` (`daemon.scripts`,
`logs`, `permissions`) y `scripts.control` (`daemon.start`, `stop`, `reload`): los necesita el módulo
**y** quien lo llama, y también los módulos de en medio. Un módulo que puede todo no se lo presta a
quien no puede: `laptop has no permission to stop "backups" (it needs scripts.control "backups")`.
Vale igual para otro equipo, un script de este y otro módulo; root puede todo.

**Lo que está en cola no se hace** si a quien lo pidió le cambian los permisos, lo apagan o se corta su
conexión antes de que empiece: recibe `no_permission` (`caducado` en `quien.h`). La que ya empezó sigue, pero
sin poder nada administrativo.

**No se aplica a `state.*` ni a `modules.use`:** ahí basta con lo que tenga el módulo, porque son sus
datos y las piezas con las que trabaja. Un módulo con `state.read "home.*"` puede enseñar esas claves a cualquiera
que lo use; si no debe, lo mira él con `daemon.allowed("state.read", key)`.

#### Carpetas compartidas: `daemon.files`

Un módulo llega a archivos del equipo solo dentro de las carpetas que se compartieron
(`kintsugictl access share`), que están en `shares` de `access.json`:
`"shares": [{"folder": "/home/ana/Documents", "write": false, "hidden": false}]` (64 como mucho; si falta, ninguna).
Compartir no da nada a nadie: además hace falta `shares.read` o `shares.write` sobre esa carpeta, en el módulo
**y** en quien lo llama. Con `"*"` se llega a todas las compartidas, no a todo el disco.

`daemon.files({op, path, ...})` da `{ok: true, value}` o `{ok: false, error}`. Solo en scripts instalados.

| `op` | Más datos | `value` |
|---|---|---|
| `folders` | — | Las compartidas que puede ver quien llama |
| `info` | — | `{name, dir, link, size, modified, mode}` |
| `list` | `after` | `{items, next, total}`; se sigue con `after: next` hasta que sea `null` |
| `read` | `from`, `length` | `{data, size, stamp, end}`; `data` en base64, `stamp` cambia si cambia el archivo |
| `write` | `part`, `from`, `data` | `{part}`: un trozo de un archivo nuevo, que aún no se ve |
| `finish`, `discard` | `part`, `replace` | Le pone su nombre, o lo tira |
| `copy` | `to`, `part`, `from` | `{part, at, size, stamp, done}`: dentro del equipo, por tramos; se acaba con `finish` |
| `make_dir`, `move`, `remove` | `to` en `move` | `remove` da `{more}`: se repite mientras sea `true` |

- Un trozo son 45 000 bytes como mucho (60 000 en base64: un mensaje no pasa de 64 KiB). Lo que quedó a medias
  (`.kintsugi-part-...`) se borra al pasar un día.
- **Sin salir de la carpeta** (`archivos.c`): todo se abre con `openat2` y `RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS`
  desde la compartida. No se sigue ningún enlace, aunque lleve dentro; se ve, y se puede borrar.
- **El demonio sigue siendo `kintsugi`.** `access share` (`instalador_carpetas.c`) le da permiso con una ACL
  (`setfacl`), que se pone como el dueño de la carpeta y no como root, y solo paso (`x`) por las de encima que
  sean suyas. `unshare` lo quita. No cambia el dueño ni el modo. Una carpeta de root se rechaza si `kintsugi` no llega ya.
- No se comparten `/`, `/etc`, `/root`, `/proc`, `/sys`, `/dev`, `/boot`, `/run`, `/usr`, `/var/log`, las de Kintsugi,
  ni una que contenga alguna de ellas.
- **Escribir necesita reiniciar el demonio** la primera vez: Landlock solo le deja escribir en las carpetas compartidas
  con `--write` cuando arrancó. La orden lo dice. Mirar y dejar de compartir valen al momento.
- Pruebas: `test_files`, `daemon_files`; fuzz de rutas, `fuzz_files`.

#### Cómo está el equipo: `daemon.system`

`daemon.system(what)` (y la orden `system what`), con `system.view`; en un módulo, también quien lo llama. No cambia nada
(`sistema.c`; los campos exactos, en `demonio/sistema.h`).

| `what` | Da |
|---|---|
| `"summary"` (si no se dice) | `{hostname, system, kernel, uptime_s, cpus, load, memory, swap, disks, cpu: {busy_s, total_s}, cores: [{id, busy_s, total_s, mhz, max_mhz}], network: {received, sent}}`; los tamaños, en bytes; `cpu` y `network`, acumulados desde que se encendió |
| `"processes"` | Los 300 que más memoria usan: `{total, partial, cpus, uptime_s, items: [{pid, name, user, state, threads, memory, cpu_s}]}` |
| `"services"` | `{manager, partial, items: [{name, description, state, enabled}]}` |

- `cpu_s` son segundos gastados desde que empezó: el porcentaje sale de restar dos lecturas (`with_cpu` en kitSettings).
- Nunca da la línea de órdenes de un proceso: puede llevar contraseñas.
- Lo lee `kintsugi`, sin root. Si Linux solo le enseña lo suyo (`hidepid`), `partial` es `true`.
- Con systemd, los servicios se piden por D-Bus (`sistema_systemd.c`, 1 s como mucho). **dinit solo contesta a root**: salen los
  de `/etc/dinit.d` y si arrancan con el equipo, con `state: null`.
- Los discos de red no salen: preguntar por uno que no contesta dejaría parado al demonio.
- Pruebas: `test_system` y `daemon_system`.

#### Apps en la pantalla: `daemon.screen`

En un equipo **sin escritorio**, un módulo puede abrir una app instalada en su pantalla, también si lo pide otro equipo:

```js
!# permission screen.show "board"
daemon.screen("show", "board");      // {ok: true} o {ok: false, error}
daemon.screen("clear", "board");
daemon.screen("status", "board");    // {enabled, showing, busy, error}: busy, hay otra app; error, por qué acabó
```

- **Apagado de fábrica.** `kintsugictl access screen on`, en el propio equipo y con contraseña (`"screen": true` en
  `access.json`); no está en `REMOTAS`. Vale desde que el demonio arranca otra vez. Apagarlo vale al momento para lo siguiente
  que se pida, y no cierra la app que ya esté.
- El demonio no puede ejecutar programas (Landlock) ni llega a la pantalla. Antes de bajar de usuario lanza
  `kintsugi-installer screen` (`instalador_pantalla.c`), que sigue siendo root y solo sabe poner y quitar una app: comprueba
  que esté encendido, la firma de su token y el SHA-256 de su `.kbc`, y hace `kintsugictl run NOMBRE`. Es parte del mismo
  servicio; con él acaban los dos.
- **La app no corre como root ni como nadie:** corre como `kintsugi`, con los grupos `video`, `render` y `audio` (con él,
  también el micrófono), y Landlock solo la deja escribir en `/dev`. No tiene el grupo `input`: no lee el teclado. Por eso abre
  su ventana con `keyboard: false` (Trama).
- El ayudante dice el PID **antes** de que la app arranque: con ese PID y su hora de inicio, `run` le da los permisos de su token
  sin preguntar a polkit (`kpantalla_es`).
- `screen.show` hace falta en el módulo y en quien lo llama. Una app cada vez. Cada cambio va a `audit.log`.
- Si otro programa usa la pantalla (un escritorio), la app no puede abrirla y acaba: `status` dice lo último que escribió.
- Prueba: `daemon_screen`. Con una pantalla de verdad, `tests/headless.sh` de kitCast, en una máquina virtual.

#### Una terminal desde otro equipo

```sh
kintsugictl access terminal on --user ana        # en el equipo que se quiere usar; y reiniciar el demonio
kintsugictl access allow laptop terminal.open
kintsugictl remote terminal den                  # en laptop, que se emparejó con él y lo llama den
```

```
la terminal de aquí ─▶ kintsugictl remote terminal ──wss──▶ pasarela ─▶ kintsugid ─▶ pseudo-terminal ─▶ la shell de ana
                                                             kintsugi-installer terminal: comprueba y la abre
```

- **Apagado de fábrica.** Se enciende solo en el propio equipo y con contraseña (`"terminal": "ana"` en `access.json`); no está en
  `REMOTAS`. Vale desde que el demonio arranca otra vez: apagado, el ayudante ni existe. Apagarlo, cambiar la cuenta o quitar el
  permiso cierra las abiertas en un segundo.
- **La cuenta es una para todos** y se elige al encenderlo: nunca root ni la del demonio, y tiene que poder entrar. Es entrar
  sin contraseña: quien tenga `terminal.open` (o `admin`) puede todo lo que pueda ella, también `sudo` con la suya.
- **No se fía del demonio** (`instalador_terminales.c`): recibe el token entero y comprueba la firma, la fecha, que siga
  guardado, el permiso y el interruptor. Abre el pseudo-terminal, pasa a la cuenta con sus grupos y le da al demonio solo el lado de
  fuera. Un demonio con un fallo sí podría escribir en una terminal ya abierta.
- **El protocolo** (`demonio/terminales.c`), solo desde otro equipo y una por conexión: `terminal open COLUMNS ROWS` contesta
  `{"ok":true,"user":"ana"}`; desde ahí llegan solos `{"ok":true,"data":BASE64}` y, al final, `{"ok":true,"exit":CODE}`.
  `terminal write BASE64` y `terminal resize COLUMNS ROWS` no contestan, salvo un error. La pasarela no cambia.
- Si el otro lado no recibe, se deja de leer la terminal y el programa espera. Si es el programa el que no lee, se guarda 1 MiB.
- Al cortarse la conexión o parar el demonio, la shell recibe `SIGHUP`: lo que deba seguir, con `tmux` o `nohup`.
- En `audit.log` queda quién la abrió y con qué cuenta (`terminal.open`), nunca lo que se escribe ni lo que sale.
- El cliente (`remoto/terminal.c`) junta lo tecleado cada 20 ms, por el límite de la pasarela. Sale con el código de la shell, o
  255 si no se abrió o se cortó.
- **Con systemd** el ayudante hereda el encierro del servicio (`kintsugi.service`): en esa terminal `sudo` no funciona, y `/usr` y
  `/etc` no se pueden cambiar. Con dinit no hay ese encierro.
- No pasa por PAM: ni sus límites, ni `XDG_RUNTIME_DIR`, ni una sesión de `logind`.
- Prueba: `daemon_terminal`.

#### `audit.log`

Una línea JSON por acción: `{"time","who","through","action","target","done","why"}`. `who` es
`remote.NAME`, `user.NAME` o `script.NAME`; `through`, el módulo por el que se hizo.

- Se anotan: `start`, `stop`, `reload` y `shutdown` (por el socket o por un módulo), los cambios de
  `access.json`, lo que se niega a un equipo remoto, lo que se niega a un módulo o a quien lo llama en lo
  administrativo, y las autorizaciones que polkit no dio.
- De `daemon.files`: lo que se acaba de escribir, las carpetas nuevas, mover y borrar, y lo negado. Leer y cada trozo, no.
- **No se anotan** las escrituras y borrados del estado global (solo los negados a un equipo remoto),
  ni las llamadas normales a módulos. Nunca lleva claves, contraseñas ni valores.
- Como mucho 30 negadas o fallidas por minuto **de cada uno**; de las demás queda una línea con
  cuántas fueron. Así quien insiste no echa del registro lo anterior ni tapa a los otros. Los textos
  largos se recortan. Al pasar de 8 MB se guarda como `audit.log.1`.
- Los cambios de `access.json` los copia el demonio de sus últimos 32 (`changes`), con la hora en que se hicieron.
  Cuál fue el último lo guarda en `state/access.serial`: los que se hagan con el demonio parado se apuntan al arrancar.

### Bucle principal

El hilo del demonio espera con `poll()` (como mucho 250 ms) sobre:

- el descriptor de `inotify`,
- el socket de control y cada conexión,
- una tubería donde escriben los manejadores de señales (SIGTERM, SIGINT,
  SIGHUP) y los hilos de polkit cuando tienen respuesta.

Cada vuelta revisa los scripts (terminados, errores, reinicios pendientes),
responde las `wait` y `follow`, y cada 2 s guarda el estado global si
cambió (`state/global.json`; las claves `tmp.*` no se guardan). El
scheduler sigue en sus propios hilos; el demonio solo añade y quita VMs.
SIGTERM detiene los scripts, el scheduler y sale con código 0.

### Registro

`/var/log/kintsugi/daemon.log`, nivel INFO por defecto (`VM_LOG_LEVEL` sigue
teniendo prioridad). Sin colores (se quitan los códigos ANSI). Cada script
tiene además su propio registro en memoria (`kintsugictl logs NAME`).

## Servicios

### dinit (Artix): servicio del sistema

`kit/vm/kintsugi.dinit.in` se instala como `<prefijo>/lib/dinit.d/kintsugi`
(`/usr/local/lib/dinit.d`, una de las carpetas donde dinit busca servicios
del sistema). dinit lo arranca como root; el propio `kintsugid` crea sus
carpetas con sus dueños y luego baja al usuario `kintsugi` (`--user`),
así que los scripts nunca corren como root:

```
type                   = process
command                = @CMAKE_INSTALL_PREFIX@/bin/kintsugid --user kintsugi
depends-on             = dbus
restart                = on-failure
restart-delay          = 2
restart-limit-count    = 3
restart-limit-interval = 60
stop-timeout           = 10
log-type               = buffer
```

`depends-on = dbus` porque hace falta para hablar con polkit (`polkitd` lo
arranca dbus cuando se necesita; no tiene servicio propio en dinit).
`cmake --install` crea el usuario `kintsugi` si no existe
(`useradd -r -s /usr/bin/nologin`); la clave de firma la crea el ayudante en
la primera instalación.

La opción `KINTSUGI_INIT` (`dinit`, `systemd` o `none`) elige qué servicio
se instala; por defecto se detecta el sistema de inicio en marcha.
`KINTSUGI_USER` cambia el usuario.

```sh
cmake --preset system && cmake --build --preset system
sudo cmake --install out/build/system       # binarios, plugins, ayudante, servicio, polkit
sudo dinitctl enable kintsugi               # arrancar con el sistema
sudo dinitctl start kintsugi
kintsugictl status
sudo dinitctl stop kintsugi                 # SIGTERM; 10 s antes de forzar
```

El preset `system` es Release con los plugins en
`<prefijo>/lib/kintsugi/plugins` (los otros presets los buscan en la carpeta
de compilación).

### systemd (otras distribuciones)

`kintsugi.service.in`: `Type=simple`,
`ExecStart=@CMAKE_INSTALL_PREFIX@/bin/kintsugid --user kintsugi`,
`Requires=dbus.service` y `Restart=on-failure`. Se instala en
`<prefijo>/lib/systemd/system`.

### polkit

- `org.kintsugi.daemon.policy` se instala en `KINTSUGI_POLKIT_DIR`
  (`/usr/share/polkit-1/actions` por defecto, que es donde polkit lo busca).
- El ayudante `kintsugi-installer` se instala en `<prefijo>/lib/kintsugi/`;
  la acción `org.kintsugi.install` lo nombra con
  `org.freedesktop.policykit.exec.path`. Comprueba todo lo que recibe porque
  corre con root, y rechaza `--data` si lo lanzó `pkexec`.
- Dependencias: `libcrypto` de OpenSSL (SHA-256 y Ed25519, necesaria) y
  `dbus-1` (opcional: sin ella el demonio compila pero niega todo lo que
  necesita polkit, salvo a root). En ejecución: `polkitd`, `pkexec` y
  `pkttyagent`.

## Para probar sin instalar

```sh
kintsugid --data /tmp/k --test-permissions yes &   # polkit falso: "sí"
export KINTSUGI_DATA=/tmp/k KINTSUGI_SOCKET=/tmp/k/kintsugi.sock
export KINTSUGI_INSTALLER=out/build/debug-asan/kit/vm/kintsugi-installer
kintsugictl install app.pz --yes
kintsugictl status
```

Con `--data` todo (claves, scripts, estado, socket, registro) va en esa
carpeta y no se exige root. `--test-permissions yes|no` solo se acepta junto a
`--data`. `KINTSUGI_DATA` hace que el cliente lance el ayudante sin
`pkexec`.

## Pruebas

`tests/demonio/run.sh` (prueba `demonio` de ctest), con `--data` y
`--test-permissions`, comprueba:

- Con el demonio parado: el mensaje con `dinitctl start kintsugi` y código 2.
- Instalar: muestra los permisos, deja `.pz`, `.kbc` y el token firmado, y el
  script se ejecuta en el demonio usando su espacio y sus permisos.
- `status --json` es JSON; `status` redirigido no lleva colores.
- Un script con error queda en `error` y no tumba al demonio ni a los demás.
- `permissions grant|revoke` vuelve a firmar el token.
- Tokens: una `serial` vieja, un `.pz` cambiado o permisos editados a mano en
  el token hacen que no valga; al restaurarlo vuelve a valer.
- Un script sin instalar lee con su permiso, usa `tmp.<pid>.*`, no puede
  salirse de lo pedido y no deja nada guardado; sin `!# permission` no tiene
  estado global; con polkit diciendo que no, no se ejecuta.
- `logs -f` recibe las líneas nuevas; `remove` borra los archivos.
- SIGTERM: sale con 0 en menos de 2 s y guarda el estado global.

En `tests/demonio/checks/`, además: `pairing.py` (códigos y `gateway.conf`; usa
`two_users.c`, el mismo `kintsugid` viendo a la prueba como otro usuario cuando hace
de pasarela), `requests.py` (que lo pida el otro equipo), `access.py` (`access.json`, quién llama a un módulo y `audit.log`, con ese mismo
`kintsugid`) y `gateway_setup.py` (`kintsugi-installer gateway-...` con dinit y con systemd: con
`KINTSUGI_DATA`, el ayudante busca `/usr/bin`, `/run`, `/etc` y `/proc` en `DATA/root`,
donde la prueba pone programas de mentira).

Pasa con ASan y con TSan. Lo que necesita root (dueños de los archivos,
polkit de verdad, bajar al usuario `kintsugi`) no lo cubren las pruebas
automáticas.

## Decisiones abiertas

- Servicio del sistema con el usuario `kintsugi` (propuesto) frente a root:
  con root los scripts instalados podrían hacer cualquier cosa en el equipo.
  Consecuencia: los scripts instalados no ven tu carpeta personal ni tu
  sesión gráfica, así que no pueden abrir ventanas de Trama. ¿Hace falta un
  permiso `archivos.leer` para darles acceso a carpetas concretas?
- ¿Recibir scripts por la red con `kit/Server`, o solo por el socket local?
- ¿Leer el estado global desde un script sin instalar debería pedir
  contraseña (propuesto: `auth_self`) o bastar con confirmar?
- ¿Un agente gráfico de polkit al iniciar sesión (ahora no hay ninguno en
  marcha) o solo la terminal con `pkttyagent`?
