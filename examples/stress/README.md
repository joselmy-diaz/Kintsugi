# Prueba de estrés: procesos, esperas y datos compartidos

(La carga de CPU, sin el demonio, es `cpu.pz`: `kintsugictl examples/stress/cpu.pz -- 30`.)

Escrita solo en Kintsugi. Una ventana (`stress.pz`) lanza procesos de verdad
con `vm.run`, los mata al vencer su plazo y comparte datos con ellos a
través de módulos del demonio (nunca memoria compartida). Combina cuatro
casos:

| Caso | Qué hace | Qué comprueba |
|---|---|---|
| 1. Falsa compartición + asincronía | 8 procesos cambian cada uno su contador: todos en un módulo (`slots.pz`, un solo actor) o uno por módulo (`lane1..4.pz`), en ráfagas o repartidos con `await` | Que no se pierda ninguna actualización y cuánto sube la latencia (p99) por compartir el actor |
| 2. Contención entre procesos + await | La ventana toma un cerrojo y se suspende en un `await` con él; esperas circulares AB/BA con detector (`locks.pz`) y "educadas" (sonda de livelock); un círculo de llamadas `ring_a → ring_b → ring_a` dentro del demonio | Que la ventana siga dibujando, que el cerrojo pase enseguida, que se detecten los deadlocks y que el demonio niegue el círculo en el acto y siga sirviendo |
| 3. Ráfagas de procesos | 6 rondas de 4 a 11 procesos que escriben transacciones de varios pasos (`ledger.pz`) bajo cerrojos de fila y se matan a mitad | Que `a + b` no cambie, que no quede nada pendiente ni tomado, que no queden procesos ni descriptores |
| 4. Saturación y backpressure | 3 productores mandan 150 000 mensajes pequeños y mensajes de 48 KB a una cola acotada (`queue.pz`) que vacía despacio un consumidor | Que lleguen todos, una vez y en orden, que la cola no pase del límite, que los productores esperen y que un mensaje de 70 KB se niegue sin romper nada |

## Cómo se ejecuta

```sh
kintsugictl install examples/stress/stress.pz   # instala sus 11 módulos (lleva !# app: no se arranca solo)
kintsugictl examples/stress/stress.pz           # desde su carpeta: lee workers/
```

- **Una sola ventana**: al abrirse pide el puesto a `hub.pz` y le manda un
  latido cada segundo. Si ya hay otra abierta, escribe
  `The stress test is already open in another window.` y no se abre. Si la
  ventana se cierra mal, el puesto queda libre a los 3 s.
- "Run all" tarda alrededor de un minuto y guarda `stress-results.json` en
  la carpeta desde la que se ejecutó.
- `workers/` son los programas de los procesos: `stress.pz` les pone delante
  sus `!# connect` y sus variables y `workers/common.pz`. Solos no compilan.
- Los parámetros (procesos, mensajes, límites) están al principio de
  `stress.pz`.

## Resultados (2026-12-16, release, demonio de prueba con `--test-permissions once`)

`once` hace de polkit: dice que sí una sola vez (a la ventana) y que no a
todo lo demás. Pasan los cuatro casos con la ventana de verdad (Xvfb, con un
clic en "Run all"). Los 96 procesos heredaron sus permisos de la ventana
(96 líneas `inherits permissions` en el registro del demonio): con polkit de
verdad no se pide ninguna contraseña más. También pasa sin ventana con ASan
y TSan, sin ningún aviso ni en el demonio ni en el cliente.

- Caso 1: ninguna actualización perdida, con los trabajadores a 1000
  llamadas por segundo (antes 80). Se hacen 8000–10 000 llamadas por segundo
  entre todos, con un p99 de 1,4–2,4 ms. Compartir un módulo apenas sube el
  p99 (1,1×).
- Caso 2: con la ventana suspendida en un `await` y el cerrojo tomado se
  dibujaron 70 frames y el más largo duró 28 ms. El cerrojo pasó en 1 ms.
  El detector vio 5 deadlocks y los 10 turnos terminaron. Sin detector hubo
  9 reintentos, y también terminaron. El círculo de llamadas entre módulos
  **se niega en 5 ms** (código `cycle`; antes tardaba 7 s). Después los dos
  módulos responden.
- Caso 3: 54 procesos, todos matados a mitad. Se mantuvo `a + b`, sin
  transacciones pendientes ni cerrojos tomados, sin procesos sobrantes y
  con los mismos descriptores.
- Caso 4: llegaron los 150 036 mensajes, sin pérdidas ni duplicados (21 000
  por segundo). La cola se quedó en 2000/2000 mensajes y en 390/390 kB. La
  memoria del demonio pasó de 11,4 a 12,9 MB.

## Lo que se arregló en C (`docs/implementation/estres-procesos.md`)

1. **Permisos de los hijos**: `vm.run` pide al demonio un pase (`delegate`)
   y se lo da al hijo en `KINTSUGI_GRANT`. El hijo hereda (`inherit`) solo lo
   que su padre tiene, y solo si de verdad desciende de él y es del mismo
   usuario. Si el pase no lo cubre, se pregunta a polkit como siempre.
2. **Tope de peticiones**: `module_call` y `module_get` tienen su propio tope,
   de 2000 por segundo por conexión. El de 100 sigue para lo demás.
3. **Círculos entre módulos**: el demonio sigue quién está esperando a quién y
   niega en el acto una llamada que se esperaría a sí misma.
4. **Llamadas a módulos sin congelar la ventana**: en un evento de Trama (o
   donde la VM se puede suspender) una llamada a un módulo es una espera, y
   la ventana sigue dibujando. Al terminar, la vista se rehace.
5. **`vm.run`**: el plazo se cumple exacto aunque el hijo no escriba nada.
   `cancel(w)` lo mata, y su salida llega línea a línea.

## Lo que sigue sin poderse (o se deja por estabilidad)

1. **Falsa compartición real** (líneas de caché de 64 bytes). Necesita
   hilos y memoria compartida en el mismo proceso. Kintsugi no tiene hilos
   en los scripts y la regla del proyecto es no usar memoria compartida
   entre procesos. Aquí se mide lo equivalente con actores: variables
   distintas detrás de una misma cola.
2. **Un módulo atiende de una en una y no puede hacer `await`** dentro de sus
   funciones. Es lo que hace que no se pierdan actualizaciones sin
   cerrojos. "Tener un cerrojo tomado durante un await" se prueba del lado
   del cliente, con cerrojos con plazo.
3. Los topes del demonio (5 s por llamada, 256 en cola, 64 KB por valor, 2000
   llamadas por segundo) siguen: se niegan limpiamente en vez de llenar la
   memoria.
4. `vm.run` no da el PID del hijo: se mata con el plazo o con `cancel(w)`.
5. Solo se ven los descriptores del propio proceso (`/proc/self/fd`). Del
   demonio se ve la memoria, con `vm.state()` desde `hub.pz`, que corre
   dentro de él.
