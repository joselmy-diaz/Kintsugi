# Depurar un programa (`kintsugictl debug`)

Ejecuta un `.pz` de forma que otro programa, como un editor, lo pare, lo lleve paso a paso y vea sus valores.
partinIde lo usa: clic a la izquierda de una línea para poner un punto de parada, y F6.

```sh
mkdir -m 700 /tmp/session
kintsugictl debug --control /tmp/session app.pz -- argumentos
```

La carpeta tiene que ser de quien lo ejecuta y de nadie más (`chmod 700`): quien escribe en ella maneja el programa
y ve sus valores. Lo que el programa escribe y lee sigue yendo por su terminal.

- **`orders`**: lo que se le pide. Se añade una línea por orden (JSON acabado en `\n`).
- **`events`**: lo que contesta y lo que pasa, una línea cada vez. Es todo ASCII (`\u00e9`): se puede leer por trozos.

El programa no empieza hasta la primera orden `continue`. Los puntos de parada se ponen antes.

## Órdenes

| Orden | Qué hace |
|---|---|
| `{"do": "breakpoints", "files": {"/ruta/app.pz": [12, 40]}}` | Todos los puntos de parada (sustituyen a los de antes). Vale también mientras corre |
| `{"do": "continue"}` | Empieza, o sigue hasta el siguiente punto |
| `{"do": "over"}` | Hasta la línea siguiente, sin entrar en las funciones |
| `{"do": "in"}` | Hasta la línea siguiente, entrando |
| `{"do": "out"}` | Hasta volver de la función |
| `{"do": "pause"}` | Lo para donde esté. Si espera algo (un `await`, una ventana quieta), cuando siga |
| `{"do": "scopes", "frame": 0}` | Las variables de una función de `stack` (0, la de arriba) y las del programa |
| `{"do": "values", "ref": 3, "from": 0}` | Lo de dentro de un objeto o un arreglo, 200 cada vez |

Menos `breakpoints` y `pause`, solo se atienden con el programa parado.

## Eventos

| Evento | Cuándo |
|---|---|
| `{"event": "breakpoints", "files": {"/ruta/app.pz": [[12, 13], [40, 0]]}}` | Contesta a `breakpoints`: la línea pedida y donde para de verdad. Una sin código baja a la siguiente que lo tiene; `0`: no hay, o el programa no usa ese archivo |
| `{"event": "stopped", "reason", "file", "line", "message", "stack"}` | Se paró. `reason`: `breakpoint`, `step`, `pause` o `error` (`message` dice cuál; se puede seguir). `stack`: `[{function, file, line}]`, la que se ejecuta primero |
| `{"event": "scopes", "frame", "locals", "globals"}` | Contesta a `scopes` |
| `{"event": "values", "ref", "from", "total", "values"}` | Contesta a `values` |
| `{"event": "exited", "code"}` | Terminó |

Un valor es `{name, text, type, ref}`: `text`, en una línea; `ref`, el número con el que se pide lo de dentro (0 si no
hay nada). Los `ref` valen hasta que el programa sigue.

## Qué tener en cuenta

- Corre sin JIT y de instrucción en instrucción: unas dos veces más lento. Sin `debug` no cuesta nada.
- Mientras está parado no hace nada más: una ventana no se redibuja y no contesta a nadie.
- Si la carpeta desaparece, un programa parado termina ahí con código 1, sin ejecutar nada más; uno que corre sigue solo.
- Se depura lo que se compila de un `.pz`. No un `.kbc`, ni los módulos y scripts instalados en el demonio, ni lo que corre en
  otros hilos (`parallel`) o en otros procesos (`vm.run`).
- Una llamada escrita en varias líneas se hace en la última: para entrar en ella, `in` en esa línea.
