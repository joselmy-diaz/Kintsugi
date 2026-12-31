# Plugin `fs`: archivos desde los scripts

`kit/vm/plugins/fs.c` y `fs_manage.c` (`plugins/libfs.so`). Lee, escribe,
lista, mueve y borra archivos.
Para la visión general del lenguaje, ver [lenguaje.md](../lenguaje.md#leer-y-listar-archivos).

## Funciones

| Función | Devuelve |
|---|---|
| `fs.read(path)` | El archivo entero como texto, o null |
| `fs.lines(path)` | Arreglo de líneas sin el salto (`\n` o `\r\n`), o null. Sin línea vacía tras el último salto |
| `fs.json(path)` | El valor del JSON (objetos, arreglos, textos, números...), o null |
| `fs.write(path, valor)` | `true` si se escribió. Reemplaza el archivo. Un valor que no es texto se escribe como JSON |
| `fs.write(path, valor, {mode: 384})` | Igual, con esos permisos (384 es 0600: solo el usuario) desde que se crea |
| `fs.append(path, valor)` | Igual, pero añade al final (crea el archivo si no existe) |
| `fs.read_base64(path, from, size)` | Sus bytes en base64 (todos, o `size` desde `from`), o null |
| `fs.append_base64(path, text)` | Añade al final los bytes de ese base64: para recibir un archivo por trozos |
| `fs.exists(path)` | `true` si existe (archivo o carpeta) |
| `fs.is_dir(path)` | `true` si es una carpeta |
| `fs.info(path)` | `{size, modified, dir, link, mode}`, o null si no existe |
| `fs.real(path)` | La ruta absoluta sin enlaces, `.` ni `..`, o null si no existe |
| `fs.rename(from, to)` | Mueve o cambia de nombre un archivo o una carpeta, de una vez; `true`/`false` |
| `fs.temp_dir(prefix = "kintsugi-")` | Crea una carpeta vacía que solo ve el usuario (0700) en `$TMPDIR` o `/tmp` y da su ruta, o null |
| `fs.remove_all(path)` | Borra una carpeta con todo lo que tiene; `true` si ya no existe |
| `fs.list(dir = ".", {hidden: false})` | `[{name, path, dir, size}]` ordenado por nombre, o null si la carpeta no se puede abrir |
| `fs.dir()` | La carpeta del script |
| `fs.cwd()` | La carpeta desde la que se ejecutó el programa |

En `fs.list`, `dir` es `true` para las carpetas, `size` son los bytes de un
archivo (0 en carpetas) y `path` es `dir + "/" + name` tal como se escribió
`dir`, así que se puede volver a pasar a `fs`. Sin `{hidden: true}` no salen
los nombres que empiezan por `.`.

## Datos, permisos y carpetas enteras

- **`fs.info`**: `size`, los bytes de un archivo (0 si no lo es); `modified`, la
  última modificación en segundos y nanosegundos, como texto
  (`"1798261036.123456789"`: como número perdería precisión), para comparar si
  cambió; `mode`, los permisos como número (420 es 0644). `link` es `true` si es
  un enlace simbólico; lo demás es de a donde apunta. De un enlace roto, los datos
  del propio enlace. El reloj de los archivos va a saltos de unos milisegundos:
  dos escrituras muy seguidas pueden dar el mismo `modified`.
- **`fs.write` con `{mode}`**: un número de 0 a 511 (0777), exacto (la `umask` no lo
  recorta). Un archivo que ya existía cambia de permisos antes de vaciarse, así que
  lo nuevo nunca está más abierto; quien ya lo tenía abierto lo sigue leyendo. Solo
  archivos normales. Sin `mode`, los de siempre. Mal escrito: `false`, y no se toca nada.
- **`fs.rename`** reemplaza un archivo que ya estaba en `to`: quien lo lee ve el de
  antes o el nuevo, nunca uno a medias. De un disco a otro no copia: da `false`.
- **`fs.remove_all`** no sigue enlaces: los borra, no a lo que apuntan (tampoco con
  `/` al final). Se niega (null) con `""`, `/`, la carpeta personal, las que la
  contienen y las rutas que acaban en `.` o `..`. No entra en otro disco montado
  dentro. Se para en lo primero que no puede borrar y da `false`: lo anterior ya no
  está. También vale para un archivo.
- Un argumento mal escrito en estas funciones (menos `write`) da null y un mensaje.

En un módulo limitado a sus carpetas (`kintsugictl module`), Landlock para lo que
abre, cambia o borra, pero no `stat` ni `realpath`: por eso `fs.info` y `fs.real`
miran allí si se puede leer su carpeta, y de lo de fuera dan null (de un enlace que
sale, los datos del enlace).

## Rutas

- Las relativas lo son a la **carpeta del script** (`kvm_script_path` de
  `kintsugi_vm_api.h`), como `charget`, `!# import` y las imágenes de Trama.
  Así `fs.read("data/config.json")` funciona igual con
  `kintsugictl main.pz` que con `kintsugictl ~/proyecto/main.pz` o
  `kintsugictl run app`.
- En la shell no hay script: son relativas a la carpeta actual.
- `~/` es la carpeta personal.
- Las absolutas (`/etc/hostname`) se usan tal cual.

## Errores

Nada lanza un error: lo que no se puede hacer da null (o `false`), y el
motivo se escribe como información del registro. Para verlo:

```sh
kintsugictl -d programa.pz
# ℹ️  [INFO] fs.read: could not open data/x.txt: No such file or directory
```

Se leen como mucho 64 MB por archivo.

## En el demonio

Los scripts instalados en el demonio no pueden usar `fs`: corren como el
usuario `kintsugi` y sus permisos (`!# permission`) no cubren archivos. Cada
llamada da null y el registro del script (`kintsugictl logs NOMBRE`) dice
`fs.read is not available to scripts installed in the daemon`. Las apps
(`!# app`, `kintsugictl run`) sí pueden: corren en tu sesión.

## Pruebas

- `tests/fs/` (`FsManage`): `info`, `real`, `rename`, `temp_dir`, `write` con
  `{mode}` y `remove_all`. `run.sh` prepara los enlaces y permisos, y mira el
  resultado por fuera; `manage_test.pz` no se ejecuta sin él.
- `tests/modules/run.sh` (`ModuleFolders`): lo mismo en un módulo limitado.
- `tests/demonio/files.pz` (`demonio`): en el demonio no hacen nada y lo dicen.
- `tests/lenguaje/text_nul.pz`: textos con un byte 0.
