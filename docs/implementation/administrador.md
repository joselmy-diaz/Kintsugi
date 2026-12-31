# Administrar equipos: personas, permisos y módulos

Estado (2026-12-27): **hechas las fases 1** (personas, permisos, registro y equipos emparejados que valen para
todos los programas), **2** (archivos de carpetas compartidas) **y 3** (System, solo mirar); de la 4, los accesos, los permisos y las
cuentas de Linux (faltan los servicios). Las fases y su orden, al final.

## Objetivo

Que Kintsugi sirva para administrar equipos Linux, uno o los de una empresa: quién puede entrar, a qué
archivos, scripts, servicios y usuarios llega cada uno, y qué hizo. Todo por módulos y por la pasarela, desde
kitSettings o desde cualquier programa `.pz`.

## Las cinco reglas

1. **Una sola puerta.** Quién llama y si puede lo decide `kintsugid`. Un módulo no ve claves ni comprueba contraseñas.
2. **Nada que dejar abierto.** Ni un programa con el usuario de nadie, ni otro servicio que instalar.
3. **El usuario básico es `kintsugi`.** Todo corre con él. Lo que necesita root es una lista cerrada y corta (fase 4).
4. **Cuentan los dos permisos.** Una acción pide que la pueda hacer el módulo **y** quien lo llama. Un módulo con
   mucho permiso no se lo presta a quien tiene poco.
5. **Lo que no está permitido, no se puede**, y se dice qué permiso falta. Todo cambio administrativo queda en el registro.

```
otro equipo ──wss──▶ kintsugi-gateway ──▶ kintsugid ──▶ módulo ──▶ daemon.files, daemon.system...
                                            │  quién es, qué puede         │  módulo ∩ quien llama
                                            └── access.json (de root) ◀────┘
                                                        root: kintsugi-installer, lista cerrada (fase 4)
```

## Quién entra y qué puede

Antes los permisos iban firmados dentro del token: cambiarlos hacía otro y obligaba a emparejar otra vez. Se
separa **quién es** de **qué puede**:

- El token solo dice quién es: nombre, caducidad y serie. Es lo único que guarda el otro equipo.
- `/var/lib/kintsugi/access.json`, de root (0644), dice qué puede cada uno:

```json
{"version": 1, "serial": 7,
 "groups": {"support": [{"permission": "scripts.view", "scope": ""}, {"permission": "scripts.control", "scope": "*"}]},
 "people": {"laptop": {"enabled": true, "groups": ["support"], "permissions": [{"permission": "modules.use", "scope": "settingshare"}]}},
 "changes": [{"serial": 7, "time": "2026-12-27T10:00:00", "by": "ana", "action": "access.enable", "target": "laptop"}]}
```

- Cada uno tiene **su lista** de lo que puede hacer, y puede estar en **grupos**, que tienen la suya. Puede lo de
  todas juntas. No hay roles ni grupos de fábrica: los hace quien administra. El permiso `admin` vale por todos.
- Cambiarlos o apagar a alguien vale **al momento**, también en las conexiones abiertas, sin otro código.
- Órdenes: `kintsugictl access list | allow NAME "PERMISSION SCOPE"... | revoke NAME "PERMISSION SCOPE"... | disable NAME | enable NAME | join NAME GROUP | leave NAME GROUP | group NAME --allow "PERMISSION SCOPE"... | group NAME --remove | log`.
- Los tokens de antes valen igual: quien no está en `access.json` tiene los permisos firmados en su token, y pasan
  al archivo con el primer cambio.

## Emparejar una vez, usar desde cualquier programa

`kintsugictl remote connect` (o kitSettings) guarda la conexión del usuario con un nombre. Cualquier programa suyo ve
los nombres con `daemon.remotes()` y usa uno con `daemon.connect(name)` o `KINTSUGI_REMOTE=name`: la clave la pone
Kintsugi, y ningún programa guarda su copia. Qué puede hacer lo sigue diciendo el `access.json` del otro equipo.

## Quién llama, dentro de un módulo

`daemon.caller()` da `{name, kind}` (`kind`: `"remote"`, `"user"` o `"script"`), o `null` fuera de una
llamada. Lo pone el demonio, no quien llama. `daemon.allowed(permission, target)` dice si se puede, con la regla 4.
Un módulo que llama a otro lleva a quien llamó primero, no su propio nombre.

## Permisos nuevos

| Permiso | Alcance | Qué deja | Fase |
|---|---|---|---|
| `shares.read`, `shares.write` | una carpeta | Ver, o cambiar, lo que hay en ella | 2 |
| `admin` | — | Todo lo que se puede desde otro equipo, también lo que se añada. Solo para equipos y grupos, nunca para un script | hecho |
| `system.view` | — | Memoria, disco, carga, procesos y servicios | 3 |
| `screen.show` | nombre de una app | Ponerla y quitarla en la pantalla de un equipo sin escritorio | hecho |
| `terminal.open` | — | Abrir una terminal, con la cuenta que se eligió en ese equipo. Solo para equipos y grupos | hecho |
| `access.manage` | — | Dar y quitar permisos a otros, nunca por encima de los propios | 4 |
| `services.control` | nombre del servicio | Arrancar, parar y reiniciar | 4 |
| `users.manage` | — | Crear, bloquear y quitar usuarios de Linux (hoy, `admin` con `users remote on`) | 4 |
| `scripts.install` | — | Instalar y quitar scripts, y cambiar sus permisos | 4 |

Los que ya existen siguen igual. Los tokens remotos pueden llevar todos, menos `memory.*`.

## Archivos

`daemon.files({op, path, ...})`, solo en scripts instalados y con `shares.*`. Las órdenes y el detalle, en
`vm-demonio.md`, «Carpetas compartidas».

- Se comparte una carpeta en el propio equipo, con contraseña: `kintsugictl access share FOLDER [--write] [--hidden]`.
  Queda en `shares` de `access.json`; ningún permiso, ni `"*"`, llega fuera de las compartidas.
- La ruta se abre con `openat2` desde la carpeta compartida: ni `..` ni un enlace salen de ella.
- El demonio es `kintsugi`: Linux ya le impide lo ajeno. Compartir le da paso con una ACL, y `unshare` lo quita.
  Nunca se cambia el dueño ni el modo de nada.
- Por trozos de 45 000 bytes, y escribir va a un temporal que se renombra al final.
- Se llaman `shares.*` y no `files.*` porque `!# permission files.read "~/Photos"` ya es otra cosa: las carpetas
  de un módulo que corre dentro del programa (`docs/lenguaje.md`).

Con esto kitFiles ya no tiene `share.pz`, ni su buzón ni su clave, como pasó en kitSettings.

## Lo que necesita root (fase 4)

Hecho: cambiar desde otro equipo quién entra y qué puede, los permisos de los scripts, añadir equipos y las cuentas de
Linux. Falta: servicios.

`kintsugid` arranca como root y baja a `kintsugi`. Antes de bajar lanza `kintsugi-installer serve`
(`instalador_remoto.c`): sigue siendo root, sin la VM ni la red, unido por un socket que nadie más tiene. Es parte
del mismo servicio, no otro, y acaba con él. El demonio le habla en `demonio/ayudante.c`.

```
otro equipo: daemon.admin("change", ["access-disable", "7", "phone"])
  ─▶ pasarela ─▶ kintsugid: ¿tiene admin? ─▶ serve: ¿firma? ¿guardado? ¿admin en access.json? ¿encendido? ¿en la lista?
```

- **Apagado de fábrica.** `kintsugictl access admin on`, en el propio equipo y con contraseña (`remote_admin` en
  `access.json`). Vale desde que el demonio arranca otra vez: apagado, ese proceso ni existe. Apagarlo vale al momento.
- **Lista cerrada** (`REMOTAS`): `access-permissions`, `access-groups`, `access-enable`, `access-disable`, `access-group`,
  `access-group-remove`, `access-unshare`, `remote-remove`, `permissions`, `remove` y
  `gateway-renew`, esta solo con la clave que ya hay. Nunca una orden escrita por quien
  llama, ni una shell: para eso está `terminal.open`, con su propio interruptor y nunca como root. Lo que abre puertas nuevas (instalar, compartir carpetas, poner o quitar la
  pasarela, cambiar su clave y los interruptores) se hace solo en el equipo: una clave de administrador robada no puede dejar otra puerta ni código
  con esta lista, salvo que se encienda lo de abajo. Si además se encendieron las terminales, `admin` también las abre, y entonces puede lo que pueda esa cuenta.
- **No se fía del demonio:** recibe el token entero y comprueba él la firma y lo demás. Un demonio con un fallo no puede
  inventarse a nadie. Sí podría repetir el token de un administrador que se conectó, mientras valga: por eso la lista es corta.
- Un equipo no cambia su propio acceso, ni a través de un grupo: siempre queda un administrador. A un script no se le da `memory.*`.
- Cada encargo va en un proceso hijo, con 20 s. En el registro sale `remote.NOMBRE`.
- Pruebas: `daemon_admin`, que habla también con el ayudante sin el demonio delante.

**La pantalla** es lo otro que se lanza antes de bajar de usuario (`kintsugi-installer screen`): una app instalada, como `kintsugi`
y sin teclado. Va aparte, con su interruptor (`kintsugictl access screen on`) y su permiso. Ver `vm-demonio.md`,
«Apps en la pantalla».

**Las terminales** (`kintsugi-installer terminal`) son el tercero: con su interruptor (`kintsugictl access terminal on --user ana`),
su permiso y sin fiarse del demonio. Ver `vm-demonio.md`, «Una terminal desde otro equipo».

### Añadir equipos y cuentas de Linux

Decidido por el usuario (2026-12-30): también desde otro equipo, con **su propio interruptor**, apagado de fábrica:
`kintsugictl users remote on` (`remote_users` en `access.json`), que solo vale con `access admin on`. Apagar `admin` lo
apaga también. Encendido, una clave de administrador robada **sí** puede dejar otra puerta: por eso va aparte y se avisa.

- **Equipos** (`remote-add`): el demonio no contesta con la llave, sino con un código que la entrega una vez, y solo al
  equipo que lo escriba (`dar_codigo`, en `ayudante.c`).
- **Cuentas** (`access-user-add`, `-password`, `-lock`, `-unlock`, `-remove`; `instalador_cuentas.c`): con `useradd`, `usermod`,
  `userdel` y `chpasswd`, nunca escribiendo `/etc/passwd`. Desde otro equipo solo las **corrientes**: ninguna de un grupo que no esté
  en `INOFENSIVOS` (`cuentas.c`) ni nombrada en `sudoers` o `doas.conf`. Hacer administrador a alguien, solo en el equipo.
- Solo se ven las personas (uid de 1000 a 60000). Nadie bloquea ni quita la suya, ni deja de ser administrador por su cuenta.
- La contraseña va por la entrada del instalador o dentro del encargo cifrado: ni en los argumentos, ni en el registro.
- Bloquear cambia la contraseña **y** la fecha de caducidad: si no, seguiría entrando con una clave de ssh. Que esté bloqueada
  solo lo sabe root, así que se apunta en `users_off`; una bloqueada por fuera de Kintsugi no sale como tal.
- Al quitar una, su carpeta se queda y pasa a ser de root: otra cuenta puede recibir el mismo uid y la vería.
- Con systemd el servicio ya no lleva `ProtectSystem=full`, sino `yes`: el ayudante escribe en `/etc`. Sin probar en un equipo con systemd.
- Prueba: `daemon_users`, con las herramientas de verdad en un sistema de mentira (`--prefix`).

De momento basta con `admin`: `access.manage` y los demás permisos de la tabla, para dar solo una parte, no están.

## Registro

`/var/log/kintsugi/audit.log`, una línea JSON por acción que cambia algo o se niega: cuándo, quién, desde qué
módulo, qué, sobre qué y si se hizo. Nunca lleva claves, contraseñas ni el contenido de un archivo.
Escribir en el estado global (`state.*`) no se apunta: son datos, no administración.

## Lo que se ve: kitSettings

Una sección **People** sustituye a la lista de tokens de Remote access: cada persona o equipo con sus permisos y sus grupos, si está
conectado y un interruptor para apagarla. Los permisos, por colores, con las etiquetas de `permission_kinds.pz`. Al
ajustar otro equipo salen las secciones que sus permisos dejan, y ninguna más. System, cómo está el equipo. Users, las cuentas de Linux. Después: Services (fase 4).

## Lo que no se hace

- Roles (decidido por el usuario): listas por usuario y grupos.
- Otro lenguaje de reglas, ni reglas de «negar»: solo lo que se da.
- Un servidor central, LDAP o Active Directory. Primero, un equipo bien hecho; varios, cuando esto funcione.
- Entrar en la sesión gráfica de otra persona (tema, sonido): es suya.

## Fases

Cada una deja todo funcionando y probado (ASan y TSan; fuzz de `access.json` y de las rutas) antes de la siguiente.

1. **Personas y permisos** (hecha): `access.json`, conversión, `kintsugictl access`, `caller`, `allowed`, la regla 4, el
   registro y la sección People. *Hecha cuando* se cambia un permiso y la conexión abierta lo nota sin otro código, y
   un módulo con todos los permisos no le sirve a quien no los tiene.
2. **Archivos** (hecha): `daemon.files`, `access share`, y kitFiles sin `share.pz`. *Hecha cuando* fallan `..`, un enlace, una
   carrera entre los dos y una carpeta sin permiso, y se copian archivos grandes.
3. **Sistema, solo ver** (hecha): `system.view`, `daemon.system` y la sección System. Con dinit no se sabe qué servicios están en
   marcha: solo se lo dice a root, así que espera a la fase 4.
4. **Root** (a medias): el proceso con root, los accesos, los permisos de los scripts y las cuentas de Linux, hechos. Faltan los
   servicios y una revisión de seguridad aparte antes de encenderla en un equipo real.
