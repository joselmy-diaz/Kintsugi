# Apps enteras en el navegador, y módulos donde están los datos

Estado (2026-12-27): hechos los pasos 1 a 4 y el 6. El 5, sin empezar.

## La regla

El código corre donde está la app; lo que se pide a un módulo corre donde está el
módulo. Vale igual en una ventana y en el navegador:

| En la app | Ventana | Navegador |
|---|---|---|
| `fs.read("x")` | tu equipo | error al compilar: no existe |
| `pick.file()` | diálogo del escritorio | selector del navegador |
| `photos.list()` (`!# connect`) | el servidor elegido | el servidor elegido |

## Hecho

1. La VM web ejecuta el bytecode v10 (`try`, `...rest`, los métodos nuevos).
2. `KINTSUGI_PLACE="the browser: http ..."` dice al compilador qué módulos
   hay en el destino; importar otro es un error con su línea. La lista de la web es
   `KintsugiWed/site/plugin/place`. Los de `lib/` no se miran.
3. `pick` (KintsugiPlugins y VM web): elegir, leer por trozos y guardar.

## 4. Módulos con acceso a carpetas

```js
// photos.pz
!# module
!# export list, add
!# permission files.read "~/Photos"
!# permission files.write "~/Photos/new"
!# import "fs"
```

Hecho: `kintsugictl module` (`ctl/module.pz`, `ctl/src/confine.c`) y
KintsugiServer/`modules/`. Pruebas `ModuleFolders` y `ServerModules`.

**Quién lo ejecuta.** El demonio corre como `kintsugi`, no ve tu carpeta personal
y tiene `fs` prohibido. Para tus archivos, lo ejecuta `kintsugi-server` con tu usuario:
un proceso por módulo (`kintsugictl module serve`), que comparten las páginas.

**Qué lo limita:**

- Landlock (el núcleo de Linux) deja al proceso solo sus carpetas y lo que necesita
  para arrancar (`/usr`, los plugins). Vale para todo el proceso, no solo para `fs`; ni
  `..` ni un enlace simbólico salen de ahí. Tampoco hay red, según la versión del
  núcleo. Sin Landlock no se ejecuta. (La idea inicial, `openat2` dentro de `fs`,
  solo cubría `fs`.) De lo de fuera se puede saber si una ruta existe, no leerla.
- `KINTSUGI_ONLY_PLUGINS`: la VM solo abre `fs console math parallel`, aunque el
  programa nombre otro sin importarlo.
- Las carpetas se aceptan con `kintsugictl module allow` (quedan en
  `~/.config/kintsugi/modules.json`); si pide otras, se vuelve a preguntar. La
  carpeta personal entera y `/` no se admiten.
- La página solo llama a los `!# export` de los módulos que conecta, con su sesión,
  su `Origin` y JSON.

**En una ventana**, `!# connect` a un módulo con permisos de carpetas o `computer` lo
mete dentro del programa, como `!# import`: el mismo código vale en los dos sitios.

**`!# permission computer`**: el módulo hace lo que puede el usuario, con todos los plugins
y sin Landlock. Hay que aceptarlo y además arrancar `kintsugictl server --computer`. Lo usan
Settings y partinIde (`computer.pz`) y la guía (`library.pz`). worm guarda sus redes con uno de
carpetas (`worm_networks.pz`).

## 5. Elegir el servidor

```sh
kintsugictl host add home wss://home:7443/   # pide el token sin enseñarlo
kintsugictl --host home app.pz
```

- El token sale de `kintsugictl remote add` en la otra máquina, como hoy, con sus
  permisos y su caducidad. Se guarda en `~/.config/kintsugi/hosts.json` (0600);
  nunca en el código, en `project.pz` ni en los argumentos.
- `project.pz` puede decir uno por defecto: `!# host "home"`. `--host` le gana.
- Varios a la vez: `!# connect "photos" at "home" in photos`. Hoy hay una sola
  conexión por proceso (`g_remoto`): pasa a ser una por nombre.
- En el navegador, el token no se da a la página: `kintsugi-web` hace de
  intermediario. (Hoy `KINTSUGI_REMOTE_TOKEN` sí llega a la página.)

## 6. Borrar el modo antiguo

Hecho el 26/12/2026: `--server`, `--terminal`, las apps que corrían en el servidor y
todo lo que abría un WebSocket en `kintsugi-web`, con el protocolo remoto de Trama y de
Karakuri. Queda la pasarela (`gateway/`), para `daemon.connect` en programas nativos.

Una app instalada se abre en el navegador si su código compila para él
(`installed_program` en `host/src/apps.c`; el código lo copia `ctl/app_files.pz` al
instalar, así que hay que reinstalar las de antes). Las demás dicen por qué no se abren.

**Las que usan `fs`, `dbus` o `admin` no se abren desde el navegador hasta que
esa parte pase a un módulo.** Settings, la guía, worm y partinIde ya están pasados. En
partinIde, los plugins del usuario solo se cargan en la ventana: hay que compilarlos con el
programa (`launch.pz`).

Queda el 5.
