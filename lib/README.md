# Biblioteca de Kintsugi

Módulos escritos en Kintsugi que van **dentro de `kintsugictl`**: un
programa los importa sin tener el archivo al lado.

```js
!# import "time" in clock
console.log(clock.format(null, "ddd DD MMM, HH:mm"));
```

| Módulo | Qué da |
|---|---|
| `time` | `format(t, patrón)`, `format_utc`, `ago(t)`, `pad(n, cifras)`, `day_name`, `month_name` |
| `accounts` | cuentas de una app, solo en un módulo (`!# module`): `create`, `login`, `logout`, `user` (`docs/web.md`). `accounts/served` es la que se usa sola cuando el módulo atiende a un navegador, y `accounts/store`, lo que se guarda |
| `module_calls` | el bucle de un módulo que atiende a un navegador (lo usa `kintsugictl module`): `run` |
| `qr` | códigos QR de un texto ASCII de hasta 180 bytes: `matrix(texto)` (filas de `true`/`false`) y `terminal(texto)` (líneas para imprimir); `null` si no cabe. Los usa `kintsugictl remote pair` |
| `test` | pruebas de un programa (`kintsugictl test`): `test(nombre, función)`, `equal`, `not_equal`, `ok`, `near` |
| `neural` | redes neuronales pequeñas: `create`, `run`, `copy`, `child`, `set_code` (la fórmula de cada neurona), `set_block` e `is_block` (una capa que es un bloque de código), `weight_at`, `same_shape`, `pack` y `unpack` (para un JSON o `parallel`), `check`, `PRESETS`, y el ciclo: `clock`, `tick`, `step` |
| `neural/onnx` | guardarlas y abrirlas en ONNX: `save`, `load`, `error`, `encode`, `decode` |
| `neural/edit` | añadir y quitar partes de una red: `add_neuron`, `remove_neuron`, `add_layer`, `add_block`, `remove` |
| `neural/link` | que partinIde vea y cambie las redes de un programa en marcha: `tick`; lo demás es para el laboratorio |
| `neural/formula` | las fórmulas de las neuronas y los bloques (lo usan los demás): `parse`, `compile`, `parse_block`, `compile_block`, `trace`, `renumber`, `FUNCTIONS` |

Un nombre solo (sin `.pz` ni `./`) es un módulo de Kintsugi: uno de aquí o
un plugin que hay que importar (`fs`, `ffi`, `vm`, `daemon`, `trama`:
`!# import "fs"`). Si algún día hay un `lib/fs.pz`, ese gana. Un archivo
propio siempre lleva `.pz` o una ruta (`"./time.pz"`).

## Cómo funciona

- `lib/x/y.pz` se importa como `"x/y"`. Al compilar,
  `Interpreter/cmake_embed_lib.cmake` los convierte en un `.c` (se regenera
  si cambia un `.pz`). `Interpreter/src/modules/files.c` busca ahí los nombres solos.
- Dentro de un módulo de la biblioteca, una ruta relativa (`"util.pz"`) es
  otro módulo de la biblioteca en su misma carpeta.
- `KINTSUGI_LIB=/ruta/a/lib` los lee de esa carpeta en vez de los de dentro:
  sirve para trabajar en ellos sin recompilar.
- Si hay `lib/x/served.pz`, `"x"` es solo para módulos, y uno que ejecuta `kintsugictl module`
  recibe ese en su lugar (`accounts`).
- Nombres: letras, cifras, `_`, `-` y `/` entre partes (`"../x"` es
  una ruta, no un módulo).

## Reglas para un módulo nuevo

- `!# export` con lo que da; lo demás queda dentro.
- Comentarios en español; lo que ve quien lo usa (nombres, mensajes), en
  inglés.
- Su prueba en `tests/import/run_import.sh` (o en `tests/lenguaje/` si
  imprime algo comparable) y su fila en la tabla de arriba, en
  `pages/language/files-modules.trama` de KintsugiGuide (la guía, otro proyecto) y en `docs/lenguaje.md`.
- `modulos_import` comprueba que **todos** se importan sin avisos.
- Es código que va en el binario: mide con `tests/rendimiento/tamano.sh`
  y el arranque (importar `time` cuesta ~2 ms).
