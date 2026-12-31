# Módulos por plataforma, tipos y mejoras del lenguaje

Estado (2026-12-30): plan guardado para más adelante, sin empezar. No empezarlo sin que se pida.

**Lo que he visto**
- kitSettings, kitZigbee y kitClock cambian archivos en el teléfono con `replace` en `android/app.conf`: 6 archivos que el `.pz` no menciona y `kintsugictl check` no compara.
- Hoy `check` da por bueno `lib.greet("x")` si falta un argumento, `ui.titel` por `ui.title` y `"a" - 1`.
- Las formas de los datos ya se escriben, pero en comentarios: `// [{name, usable, url}]`. Nadie las comprueba.

## 1. `!# if`: bloques según el sitio
- `!# if phone` ... `!# else` ... `!# end`, cada uno en su línea. Dentro caben directivas y código normal.
- Sitios: `pc`, `phone` y `web`, con `or` y `not`: `!# if pc or web`, `!# if not phone`. Se decide al compilar.
- La parte de otro sitio no entra en el programa: ni sus imports, ni sus exports, ni su código.
- Se corta en un solo paso, sobre los tokens y antes de `Sugar.c`: la gramática, el bytecode y las VM no cambian. Son dos llamadas: `modules_expand` y `scan_text`.
- `kdirectives_read` (demonio y cliente) lee el texto por su cuenta: aprende los bloques, siempre como `pc`. También los `.pz` que buscan líneas `!#`: `ctl/module.pz`, KintsugiServer, partinIde y kitSettings.
- Dentro de una etiqueta de Trama no vale: ahí, una variable puesta en el bloque (`var PHONE = true;`).
- Un `!# if` sin `!# end`, un `!# else` suelto o un sitio que no existe son errores con su línea.
- El sitio se elige con `kintsugictl -i app.pz --on phone`, o `check --on phone`. Los módulos de Java no están en el ordenador, así que lo del teléfono lo comprueba `build.sh`, que ya compila con ellos.
- Los servidores web compilan como `web`; los módulos del demonio, como `pc`. Después se quita `replace` de `app.conf`.

## 2. Tipos como en TypeScript
- `type Computer = {name: string, url?: string, state: "on" | "off"}`, `Computer[]`, `string | null`, `(id: number) => boolean`.
- `function find(list: Computer[], name: string): Computer | null`, `var c: Computer = ...`, y props: `function Card({title, size = 12}: CardProps)`.
- Opcionales: un archivo sin tipos sigue igual. Se borran al compilar: mismo bytecode, misma velocidad, y las VM web y de Android no cambian.
- Los comprueba `kintsugictl check`, en un módulo aparte (`ctl/types.pz`), no el núcleo. Ejecutar un programa no los mira.
- Primera parte: argumentos, campos mal escritos, `null` sin comprobar, lo que devuelve cada función y los tipos exportados entre archivos.
- Segunda: tipos de `fs`, `trama`, `daemon` y los demás plugins, en un archivo que pone cada uno; y los props de los componentes.
- Quedan fuera genéricos propios, `class`, `interface` y `enum`. Los datos de `from_json` o de la red son `any`: los tipos no los validan.

## 3. Mejoras pequeñas
- `[1, null, 2]` pierde el `null` sin avisar y mide 2: arreglarlo (lo primero, es un fallo).
- `"a" - 1` dice «Arithmetic on types 7 and 3»: que diga `string` y `number`.
- Un parámetro que se llama como un import se toma por el archivo: que gane el parámetro.
- Añadir `finally`, `delete o.k` y patrones dentro de patrones.

## Orden
1. Mejoras pequeñas. 2. `!# if`, y pasar kitClock, kitZigbee y kitSettings. 3. Escribir tipos y borrarlos. 4. Comprobarlos, probando con kitClock. 5. Tipos de los plugins, colores en KintsugiCode y partinIde, y la guía.
- Cada paso termina con sus pruebas, ASan y TSan, `docs/lenguaje.md` y `docs/ai-guide.md`; en el 3, `same_bytecode.py`. El teléfono lo pruebas tú.
- Riesgo: el compilador no guarda un árbol del programa, así que el paso 4 necesita su propio lector y es el más grande. Mediré cuánto tarda con partinIde.

## Para decidir
- ¿`pc`, `phone` y `web`, o prefieres otros nombres? Recomiendo estos.
- ¿Un error de tipos impide ejecutar? Recomiendo que no: solo falla `check`, como en TypeScript.

## Ejemplo de `!# if`

```js
!# import "trama"

!# if phone
    !# import "scanner"
    !# import "./android/this_phone.pz" in own
    !# export scan
!# else
    !# import "process"
    !# import "./src/this_computer.pz" in own
    !# export open_folder
!# end

!# export Computer, find
```

Se descartaron la condición al final de la línea (`!# import "process" if pc`), el sitio delante
(`!# pc import "process"`) y elegir por el nombre del archivo (`own.phone.pz`).
