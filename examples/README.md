# Ejemplos de Kintsugi

Se ejecutan con el cliente desde la raíz del proyecto, una vez compilado
(`cmake --preset debug-asan && cmake --build --preset debug-asan`):

```sh
K=out/build/debug-asan/kintsugictl
```

## `language/` — el lenguaje

| Ejemplo | Qué muestra |
|---|---|
| `files.pz` | Un programa en varios archivos: `!# include` y `!# import ... in geo` (módulos en `modules/`). |
| `primes.pz` | Plugin `parallel`: el mismo cálculo en serie y repartido entre los núcleos con `parallel.map` (y cuánto tarda cada uno). |
| `waits.pz` | Esperas con `await`: varias a la vez, leer un archivo sin bloquear y mirar su estado con `check`. |

```sh
$K examples/language/files.pz
```

## `project/` — plantilla de proyecto

Lo que crea `kintsugictl init project --module` (la prueba `ProyectoInit`
comprueba que sean iguales): `main.pz` (un programa de terminal), `lib/`
(`!# import`), `modules/` (módulo del demonio), `data/`
y `tools/` (scripts de terminal con `fs`). Explicación:
[docs/proyecto.md](../docs/proyecto.md).

```sh
$K examples/project/main.pz
```

## `stress/` — prueba de estrés

Una ventana que lanza y mata procesos de verdad (`vm.run`) que comparten
datos por módulos del demonio: contención con actores, cerrojos tomados
durante un `await`, deadlocks y livelocks, ráfagas de procesos que mueren a
mitad de escribir y una cola acotada con backpressure. Solo se abre una vez.
Necesita el demonio; qué mide y qué falta: [stress/README.md](stress/README.md).

```sh
$K install examples/stress/stress.pz && $K examples/stress/stress.pz
```

`stress/cpu.pz` es la carga de CPU, en la terminal y sin el demonio: con
`parallel` comprueba que cuatro cargas (enteros, coma flotante, recursión y
memoria) dan lo mismo en todos los núcleos, mide el escalado con 1, 2, 4...
núcleos y los tiene todos al 100 % durante N segundos (10 por defecto),
mirando que el ritmo no caiga y que no se pierda ningún resultado. Mídelo
con el build release.

```sh
$K examples/stress/cpu.pz -- 30      # 30 s de carga sostenida
```

## En otros proyectos

Los de interfaces y los documentos `.trama` están en Trama (`examples/`); los
juegos, en Karakuri (`examples/`).
