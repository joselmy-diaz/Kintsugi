# Fuzzing

Entradas que vienen de fuera, probadas con datos mutados bajo ASan y UBSan
(`docs/implementation/seguridad-memoria.md`, fase 1). Solo con el preset
`fuzz` (clang + libFuzzer); no forman parte de la suite normal.

```sh
cmake --preset fuzz && cmake --build --preset fuzz && ctest --preset fuzz
```

Cada prueba corre `KINTSUGI_FUZZ_SECONDS` (30 por defecto) para detectar
regresiones. Para una ronda larga:
`cmake --preset fuzz -DKINTSUGI_FUZZ_SECONDS=1800`, o lanzar cada uno a mano.

| Prueba | Qué prueba | Cómo |
|---|---|---|
| `fuzz_json` | `json_parse` + `json_write` (socket del demonio, archivos, módulos) | libFuzzer, `corpus/json` |
| `fuzz_compile` | escáner, directivas, módulos y compilador en memoria (`parserManage`) | libFuzzer, semillas `tests/lenguaje` |
| `fuzz_bytecode` | cargador de `.kbc` (`deserializeBcMemory`), sin ejecutarlo | libFuzzer, `corpus/bytecode` (`.bin`: `.gitignore` quita los `.kbc`) |
| `fuzz_debugmap` | lector de `.kbc.map` (líneas, funciones y nombres de los errores) | libFuzzer, `corpus/debugmap` |
| `fuzz_remote` | lo que llega de una pasarela al cliente de C (respuesta 101 y tramas del servidor; `kit/vm/src/remoto/websocket.c`) | libFuzzer, `corpus/remote` |
| `fuzz_access` | `access.json`: lo que se acepta se vuelve a escribir y a leer igual, y cambia sin romperse (`kit/vm/src/demonio/acceso.c`) | libFuzzer, `corpus/access` |
| `fuzz_files` | Rutas de `daemon.files`: con enlaces, `..` y nombres ocultos no se lee ni cambia nada de fuera (`kit/vm/src/demonio/archivos.c`) | libFuzzer, `corpus/files` |
| `fuzz_daemon` | protocolo del demonio (`fuzz_daemon.py`) | órdenes mutadas desde 6 conexiones; la segunda mitad con `--gateway-user` y `remote TOKEN` (bueno, cambiado o basura) o `pair`, mientras `access.json` cambia |
| `fuzz_kbc` | cargador de `.kbc` + executor (`run_proc.sh kbc`) | `tests/lenguaje/*.pz` compilados y mutados |
| `fuzz_pz` | compilador + VM (`run_proc.sh pz`) | `tests/lenguaje/*.pz` mutados |

## Cuando algo falla

Lo que encuentran queda en `out/build/fuzz/tests/fuzz/`:

- libFuzzer: `crash_fuzz_json/crash-*` (o `timeout-*`, `oom-*`). Se repite con
  `out/build/fuzz/tests/fuzz/fuzz_json crash_fuzz_json/crash-…`.
- `daemon/hallazgos/casoN.lineas` (las últimas órdenes) y `casoN.txt` (el aviso).
- `kbc/casos/` y `pz/casos/`: la entrada y el aviso, una por firma.

Después del arreglo, la entrada que lo provocaba va al corpus (libFuzzer) o
a una prueba de regresión normal.

## Corpus

`corpus/json` es el de la ronda del 14/12/2026
minimizados (`-merge=1`). La prueba no los cambia: lo nuevo va a
`out/build/fuzz/tests/fuzz/corpus_fuzz_*`. Para incorporarlo:

```sh
B=out/build/fuzz/tests/fuzz
mkdir nuevo && $B/fuzz_json -merge=1 nuevo tests/fuzz/corpus/json $B/corpus_fuzz_json
rm -r tests/fuzz/corpus/json && mv nuevo tests/fuzz/corpus/json
```

El harness de `dc_deserialize_any` va en el repositorio de DataCore, que
aquí es un submódulo.
