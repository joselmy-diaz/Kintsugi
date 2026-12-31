# Lo que queda de planes ya hechos

Lo demás de cada uno está hecho y explicado en su sitio. Nada de esto se empieza sin que se pida.

## `!# connect` y las cuentas

Cómo se usa: [`docs/web.md`](../web.md); cómo está hecho: [`internos.md`](internos.md).

- Límite de peticiones por visitante en el propio servidor (hoy, en el proxy) y que alguien de fuera revise la seguridad.
- Cambiar o recuperar la contraseña.
- Las rutas relativas de un módulo en otra carpeta que la app: en una ventana son de la app; servido, del módulo.
- Probar un corte de conexión en la guía, en worm (Karakuri) y en `modules/example` de KintsugiServer: tienen el arreglo,
  pero solo hay prueba en partinIde (`tests/counts.js`) y Kintsugi Settings (`tests/offline.js`).
- Probarlo todo en un navegador de verdad: hasta ahora, la VM web en Node contra el servidor.
- `KarakuriGames` con TSan roza su límite de 120 s con el portátil en batería (106 s fuera de `ctest`).
- Permisos concretos en lugar de `!# permission computer`, y velocidad al publicar (`web-rapida.md`).

## El reparto de la web

Qué lleva cada proyecto: `CLAUDE.md`. Los datos guardados conservan su nombre, para no perder cuentas:
`$XDG_RUNTIME_DIR/kintsugi-web/` y las cuentas de `/kintsugi-web`.

1. Quien use `kintsugictl web` con `--site`, `--apps`, `--computer`, `link` o `user` tiene que cambiarlo por `kintsugictl server`.
2. Los sitios en `serve/` y, con el visto bueno del usuario, borrar el servidor en C: [`kintsugi-web-en-pz.md`](kintsugi-web-en-pz.md).
3. Por decidir: plugins para WebSocket y TLS a partir de `websocket.c` y `canal.c` de KintsugiGateway. Las páginas siguen sin WebSocket.

## Editar dentro de una ventana (Trama)

- Variables de `<context>` sin límite de 256 bytes (un `.trama` con un editor grande).
- En `<textarea>`: números de línea, deshacer (Ctrl+Z), rueda del ratón con alto fijo y un ancho de tabulador real.
- Recargar un `.trama` al guardarlo desde otro editor.
- Un «Kintsugi Play» (`play.pz`, en los ejemplos de Trama): editor y resultado lado a lado, para cualquier código.
- En la guía, ejemplos editables en su sitio y no en el panel.
- Un inspector que edita: cambiar un atributo de un `.trama` desde la ventana y guardarlo en el archivo (hace falta
  recordar dónde empieza y acaba cada atributo). Como herramienta aparte.

## DataCore: modo `ID32` (opcional)

Valores de 32 bits en lugar de 64, para gastar menos memoria. Hoy `KINTSUGI_VALUE_MODEL=ID32` da error. Las reglas
que ya cumple el código para que quepan los dos modos están en `CONTRIBUTING.md`.

- **Trabajo:**
  - `kvalue_id32.h` con el formato de abajo.
  - Los `double` pasan a la arena de números.
  - Aritmética con detección de desbordamiento.
  - `KINTSUGI_VALUE_MODEL=ID32` deja de dar error.
  - Presets nuevos: `debug-asan-id32` y `debug-tsan-id32`.
- **Tests:**
  - Toda la suite de DataCore en los cuatro presets, incluido
    `test_kvalue_api.c` sin cambios.
  - `test_kvalue_id32.c`:
    - Enteros en ±2^30 y desbordamiento hacia la arena.
    - null igual a 0.
    - Handles con cada campo al máximo.
    - El límite de 262 143 objetos por tipo falla de forma limpia.
  - Test de extremo a extremo en los dos modos con el mismo `.kbc` (comprueba
    que el formato no depende del modo).
  - Un plugin compilado en un modo se rechaza en el otro.
  - Benchmark: memoria por valor y tiempo de un programa numérico en `KV64` y en
    `ID32`, con los resultados guardados aquí.
- **Listo cuando:** CI corre los cuatro presets en verde y el benchmark muestra
  el ahorro de memoria esperado en `ID32`.

### Formato

```
bit 0 = 1 → entero inmediato de 31 bits:  valor = (int32_t)bits >> 1
bit 0 = 0 → handle:
  31......24 23...19 18.................1 0
  [  tipo  ] [ gen ] [      índice      ] 0
```

- null es `0` (tipo 0, índice 0); false y true son los tipos 1 y 2 con índice 0.
- No hay bit `S` en el handle: si un objeto es compartido se mira en
  `SlotMeta.flags`.
- `KV32_GEN_BITS` y `KV32_INDEX_BITS` son macros: se puede pasar un bit de índice
  a generación (gen 6, índice 17) según el perfil.
- Aritmética: `int + int` con `__builtin_add_overflow`; si se desborda, el
  resultado va a la arena de números como `TYPE_INT64`.

### Arena de números

Un pool especial por heap (por VM) para los números que no caben como inmediato:

| Modo | Qué guarda |
|---|---|
| `KV64` | `TYPE_INT64` (enteros de más de 48 bits). Uso raro. |
| `ID32` | `TYPE_INT64` y `TYPE_NUMFL` (todos los `double`). Uso frecuente. |

- Slots de 8 bytes de datos, metadatos compactos y sin candado: solo los toca la
  VM dueña.
- Los números son inmutables. Por eso `dc_share` de un número crea una copia
  congelada en el pool de números compartido, y nunca hace falta sincronizar el
  valor.
- Constantes frecuentes (`0.0`, `1.0`, `-1.0`) como slots inmortales, para no
  asignarlos cada vez.
- Asignación con caché de índices por heap, igual que el resto de pools.
