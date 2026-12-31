# Plugin `ffi`: bibliotecas C desde los scripts

El plugin `ffi` (`kit/vm/plugins/ffi.c`, con [libffi](https://sourceware.org/libffi/))
deja llamar a cualquier función de una biblioteca C (`.so`) desde un script
`.pz`, sin escribir un plugin. Es lo mismo que `ctypes` en Python o la FFI de
LuaJIT y Ruby.

Se compila solo si CMake encuentra libffi con pkg-config (`libffi-dev` en
Debian, `libffi` en Arch/Artix). El archivo es `plugins/libkffi.so`, porque
`libffi.so` chocaría con la biblioteca del sistema.

## Ejemplo

```js
var libc = ffi.open("libc.so.6");
var libm = ffi.open("libm.so.6");

var strlen = ffi.func(libc, "strlen", "size_t", ["string"]);
var pow = ffi.func(libm, "pow", "double", ["double", "double"]);
var printf = ffi.func(libc, "printf", "int", ["string"], {variadic: true});

console.log(strlen("hola"));          // 4
console.log(pow(2, 10));              // 1024
printf("%s tiene %d años\n", "Ana", 30);
```

Lo que devuelve `ffi.func` es un **objeto llamable**: se usa como una función
(`strlen("hola")`) y se puede mirar (`strlen.name`, `strlen.returns`,
`strlen.args`, `strlen.address`).

## Funciones

| Función | Qué hace |
|---|---|
| `ffi.open(path)` | Abre una biblioteca (`dlopen`). Devuelve `{path, handle}`; si no se puede, lanza el error de `dlerror`. Con `null` abre el propio programa |
| `ffi.func(lib, name, returns, [args], options)` | Busca la función y devuelve el objeto llamable. `returns` es `"void"` si falta; `options` es `{variadic: true}` (o `true`) |
| `ffi.call(f, ...)` | Igual que `f(...)` |
| `ffi.symbol(lib, name)` | Dirección de un símbolo (un número) o null |
| `ffi.string(pointer [, len])` | Lee el texto de un `char*` (hasta el 0, o `len` bytes) |
| `ffi.types()` | Los nombres de los tipos |
| `ffi.close(lib)` | Cierra la biblioteca. Sus funciones dejan de valer: llamarlas rompe el proceso |

## Tipos

| Tipo | En C | Desde el script | Hacia el script |
|---|---|---|---|
| `void` | `void` | — (solo para `returns`) | null |
| `bool` | `uint8_t` | true/false o número | true/false |
| `char` `short` `int` `long` | con signo | número entero | número |
| `ushort` `uint` `ulong` | sin signo | número entero | número |
| `int8` … `int64`, `uint8` … `uint64` | tamaño fijo | número entero | número |
| `size_t` `ssize_t` | según la plataforma | número entero | número |
| `float` `double` | coma flotante | número | número |
| `string` | `char*` | texto (null es `NULL`) | copia del texto (null si es `NULL`) |
| `pointer` | `void*` | número, texto o null | número (null si es `NULL`) |

- Un `uint64` mayor que `INT64_MAX` vuelve como negativo.
- En una función `variadic`, los argumentos que pasan de los declarados se
  convierten según su valor: entero → `int64`, decimal → `double`,
  texto → `char*`, bool → `int`, null → `NULL`.
- Como mucho 32 argumentos.
- Un texto pasado como `string` o `pointer` es el del script. Vale mientras
  dura la llamada, y después mientras el script tenga ese texto. La función
  no debe escribir en él.

## Seguridad

La FFI es insegura por naturaleza: un tipo mal declarado, un puntero falso o
llamar a una función de una biblioteca cerrada rompe el proceso. Por eso:

- Los **scripts instalados en el demonio no pueden usarla**: cada función
  da null y el registro del script dice
  `ffi.open is not available to scripts installed in the daemon` (si no, un
  script se saltaría sus permisos). Se comprueba con `kfn_outside_daemon`.
- Un script en tu sesión (`kintsugictl x.pz`, o una app con
  `kintsugictl run`) sí puede: corre con tus permisos de usuario.

## Cómo funciona por dentro

- `ffi.func` busca el símbolo con `dlsym` y guarda en el objeto la
  dirección, el tipo que devuelve y los de los argumentos. Su campo
  `__call` es una función nativa.
- La VM llama a `__call` cuando se llama a un objeto que lo tiene, y le
  pasa el objeto como `self`. Esto lo hace `vm_call_native`, en `core.c`,
  para `OP_CALL` y `vm_call`. Lo puede usar cualquier plugin.
- En cada llamada se prepara el `ffi_cif` (`ffi_prep_cif`, o
  `ffi_prep_cif_var` si es variadic) y se llama con `ffi_call`.

## Con ASan

`ffi.open("libc.so.6")` devuelve las funciones de glibc tal cual, sin pasar
por los interceptores de ASan. Por eso liberar con `free` (de glibc) algo
reservado por ASan da una fuga falsa. En release no pasa. Con
`ffi.open(null)` se usan los símbolos del programa, que sí pasan por ASan.

Prueba: `tests/ffi/ffi.pz` (`ctest -R ffi_pz`).
