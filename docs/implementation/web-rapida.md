# Apps y páginas en el navegador: ir más rápido

Estado: **sin empezar**; opciones guardadas el 24/12/2026 para decidirlas más tarde.
El código está en KintsugiWed y Trama (proyectos aparte). Qué corre en cada lado:
[`docs/web.md`](../web.md).

## Cómo va hoy

Las apps y los programas corren enteros en la página. Medido con partinIde (1900×1000, Brave sin
gráfica, de la tecla al cambio en la página): antes 29-31 ms de mediana y 7 pasos de
rueda por segundo; ahora unos 10 ms y 33-44 pasos. Lo que se hizo: pintar al acabar
cada evento, escribir solo los trozos que cambian (también al desplazar una lista),
la VM más rápida, y en partinIde guardar los paneles que no cambian y no preguntar nada
al equipo en reposo. Las pruebas que lo vigilan cuentan trabajo, no milisegundos:
`trama/tests/run_dom.js` en KintsugiWed y `tests/counts.js` en partinIde.

Las opciones 1 a 4 eran para las apps que corrían en el equipo y mandaban su dibujo por un
WebSocket: ese modo se borró el 26/12/2026.

## Opciones para las páginas (`--site`)

| | Qué | Gana | Trabajo | Dónde |
|---|---|---|---|---|
| 5 | Comprimir y guardar en caché la VM y Trama (34 archivos, 354 KB, hoy con `no-store`) | ~98 KB la primera visita y casi nada después | Pequeño | KintsugiWed: `host/src/http.c` |
| 6 | Varias peticiones de `api` a la vez (hoy, de una en una) | Una lenta no frena a las demás; los procesos no comparten variables: las sesiones, al demonio o a un archivo | Mediano | KintsugiWed: `host/src/site.c` |

## Qué elegir

- **Solo en el propio equipo:** nada, salvo que una app concreta vaya lenta.
- **Publicar una web:** la 5.
- **Usar las apps desde otra máquina:** antes hay que decidir cómo entrar de forma
  segura, porque hoy solo escucha en 127.0.0.1.

## Pendiente también

- `host/src/site.c` importa `site.pz` con el nombre `s`, que choca con un parámetro `s`.
