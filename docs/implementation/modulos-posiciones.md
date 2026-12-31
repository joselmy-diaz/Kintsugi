# Módulos del demonio por posición fija (plan)

Estado: **plan, sin implementar**. Continúa `modulos-vm.md` (`!# connect`).

## Qué se quiere

- `global.tareas` y `global.agregar(x)` no deberían buscar por nombre en cada
  acceso: el bytecode debería apuntar a una **posición fija** del módulo, como
  el índice de un arreglo.
- Esas posiciones se convierten en un **número propio de cada máquina**: en la
  misma PC no cambian; en otra PC son otras. Un número copiado de otra
  máquina, de otro script o de otra sesión no sirve (seguridad).

## Cómo es hoy (medido)

Medido con release, un demonio de prueba y `store.pt` instalado, desde un
script sin instalar (`tests/demonio/store.pt`, 80 accesos, mejor de 5):

| Acceso | Tiempo |
|---|---|
| Variable local (`local + c`) | ~0,1 µs |
| `store.count` (leer) | ~40–70 µs |
| `store.add("x")` (llamar) | ~40 µs |

Además, el demonio corta a **100 peticiones por segundo** por conexión
(`PETICIONES_POR_SEGUNDO` en `protocolo.c`): un bucle que lee un módulo 2000
veces falla con `too many requests`.

Camino de un acceso: `daemon._get("store","count")` → plugin `daemon` →
línea de texto por el socket (`module_get store count`) → el demonio busca el
script por nombre y el exportado con `strcmp` → la petición entra en la cola
del hilo del módulo → la VM del módulo lee su global por nombre → JSON →
socket → `desde_json`.

**Conclusión:** buscar por nombre cuesta menos de 1 µs de los ~50. Con solo
cambiar nombres por números ganaríamos ~1–2 %. Lo que cuesta es la ida y
vuelta (socket + despertar el hilo del módulo + JSON). El plan usa las
posiciones fijas para quitar justamente eso: con un número fijo por variable,
el valor se puede **publicar en una posición conocida** y leerla sin
preguntar al módulo.

## Diseño

### 1. Tabla de posiciones por módulo (estable en la PC)

- Cada módulo tiene un número (`state/modules/index.json`: `{"global": 1,
  "sensors": 2}`) y cada exportado una posición dentro del módulo
  (`state/modules/global.slots`: `["tareas", "actualizar", "agregar"]`).
- Las tablas solo **crecen**: un exportado nuevo va al final; uno que deja de
  exportarse queda como hueco (`null`) y su posición no se reutiliza. Así una
  posición nunca cambia de significado en esa máquina, aunque se reinstale el
  módulo o se reinicie el demonio.
- Las escribe el demonio (root) al cargar el módulo; nadie más las cambia.

### 2. El número de cada máquina: handle con firma

Un acceso se identifica con un **handle de 64 bits**:

```
[ módulo : 16 ][ posición : 16 ][ firma : 32 ]
firma = HMAC-SHA256(clave_de_la_máquina, "slot" | módulo | posición | sujeto)[0..4]
```

- `clave_de_la_máquina`: 32 bytes aleatorios que el demonio crea la primera
  vez (`state/slots.key`, 0600, root). Es distinta en cada PC y no cambia
  mientras no se borre: **en la misma PC el handle es siempre el mismo**. (La
  clave de los tokens no sirve: el demonio solo tiene la pública.)
- `sujeto`: la serie del token (script instalado) o el id de la sesión
  (script sin instalar). Un handle solo vale para quien lo recibió.
- El demonio lo comprueba en O(1): separa módulo y posición, recalcula la
  firma y compara. Si no coincide (otra máquina, otro script, un número
  inventado) responde `not_found`. Con 32 bits de firma y el límite de
  peticiones, adivinar uno no es viable.
- La firma no oculta la posición; lo que protege es que nadie puede *usar* una
  posición sin que el demonio se la haya dado tras comprobar `modules.use`.
- Los handles **nunca se guardan en disco**: se piden al enlazar (ver 3). Si se
  borra la clave, se cambia la serie del token o se revoca el permiso, los
  handles viejos dejan de valer y el script vuelve a enlazar solo.

### 3. Enlazar: del nombre al handle, una vez

- El `.kbc` sigue siendo portable: `!# connect` compila
  `global.tareas` a dos instrucciones nuevas con los nombres como operandos
  (con las referencias de v6 cada nombre ocupa 2–3 bytes):
  - `OP_MODULE_GET [módulo][exportado]` → push del valor.
  - `OP_MODULE_CALL [módulo][función][argc]` → pop de los argumentos, push del
    resultado.
- La primera vez que se ejecuta una de ellas, la VM pide el handle
  (`link global tareas` → `{"handle": N, "version": V}`) y lo guarda en la
  caché de operandos por posición (`bc->operands`, la misma que ya usan
  `LOAD_VAR` y las referencias). Las siguientes veces usa el número.
- Los scripts instalados enlazan al cargarse (el demonio conoce sus
  permisos); los que no están instalados, al abrir la sesión (se piden todos
  los handles de los módulos de su `!# connect` en una sola petición).

### 4. Leer sin ida y vuelta: valores publicados por posición

Esto es lo que trae la velocidad:

- Tras cada llamada que atiende, el hilo del módulo **publica** los
  exportados que cambiaron: `slots[posición] = {versión, valor congelado}`
  (`dc_freeze` de DataCore, que ya existe para compartir valores entre hilos).
  Cambiar la publicación es atómico (puntero + versión).
- **Script instalado (dentro del demonio):** `OP_MODULE_GET` lee
  `slots[posición]` directamente. Sin cola, sin socket, sin JSON: es indexar un
  arreglo. Objetivo: < 1 µs.
- **Script sin instalar (otro proceso):** guarda cada valor leído con su
  versión. El demonio le avisa por la sesión cuando cambia una posición que
  leyó (suscripción). Mientras no llega el aviso, leer es usar la copia local.
  Objetivo: < 1 µs con el valor en caché; una ida y vuelta binaria (~10 µs)
  solo cuando cambió.
- Opcional, fase 5: memoria compartida de solo lectura por módulo (`memfd`
  pasado por el socket con `SCM_RIGHTS`, solo a sesiones con `modules.use`).
  Es literalmente un arreglo indexado por posición `[versión, offset,
  longitud]` con seqlock: se lee sin llamadas al sistema.
- El aviso de cambio es también la base de la fase 2 de `modulos-vm.md`
  (vistas de Trama que se actualizan solas).

### 5. Llamar: más corto, pero sigue pasando por el módulo

Las funciones del módulo cambian sus datos y corren en su hilo (modelo de
actor), así que una llamada siempre va a la cola. Lo que se mejora:

- Petición binaria `mcall HANDLE` + argumentos con `dc_serialize` en lugar de
  texto y JSON.
- Dentro del demonio, la llamada va directa a la cola, sin socket (ya ocurre)
  y sin JSON.
- Objetivo: ~10–15 µs sin instalar, ~2–5 µs instalado.

### 6. Límite de peticiones

Las lecturas que salen de la caché no cuentan. Para las que sí llegan al
demonio, un cubo de fichas (ráfagas de hasta 1000, media de 100 por segundo)
en lugar del corte fijo.

## Formato del bytecode

- Instrucciones nuevas `OP_MODULE_GET = 0x47` y `OP_MODULE_CALL = 0x48`. Las
  genera solo `!# connect`.
- El handle no va en el archivo: vive en la caché de la VM (por eso el `.kbc`
  instalado no se reescribe y su token sigue valiendo).

## Fases

1. Tablas de posiciones (`index.json`, `.slots`), `state/slots.key`, petición
   `link` y caché del handle en la VM, con `OP_MODULE_GET/CALL`. Todavía por
   el camino de hoy, solo para validar el enlace y la firma.
2. Peticiones binarias `mget/mcall` por handle; el demonio ya no busca nombres.
3. Valores publicados por posición: lectura directa en los scripts
   instalados, y caché con avisos de cambio en los no instalados.
4. Límite por cubo de fichas; medir con `tests/rendimiento/` (añadir un
   programa que lea y llame a un módulo).
5. (Opcional) memoria compartida de solo lectura.

## Pruebas

- La misma PC da el mismo handle tras reiniciar el demonio y reinstalar el
  módulo; otra clave (`slots.key` distinto) da otro.
- Un handle de otra sesión o con la firma cambiada da `not_found`.
- Quitar un exportado deja su posición como hueco: el handle viejo da
  `not_exported` y uno nuevo no la reutiliza.
- Una lectura en caché ve el valor nuevo tras una llamada de otro script.
- ASan y TSan (la publicación de valores entre hilos es el punto delicado).
