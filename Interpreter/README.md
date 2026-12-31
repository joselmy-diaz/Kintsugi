# Interpreter: del `.pz` al bytecode

El escáner, la gramática y el compilador. Lo usa `kintsugictl` (y la prueba de
fuzzing `tests/fuzz/fuzz_compile.c`); la VM no lo necesita. El lenguaje está en
`docs/lenguaje.md` y cómo funciona por dentro, en `docs/implementation/internos.md`.

```
.pz ── scannerAr ──▶ tokens ── modules_expand ──▶ tokens de todos los archivos
                                                          │ parserManage
      .kbc ◀── parserSaveKbc ── bytecode ◀── piece_link ◀── gramática + compiler/
```

| Archivo (en `src/`) | Qué hace |
|---|---|
| `Scanner.c`, `MarkupScanner.c`, `ScanText.c` | El texto, en tokens: el código, las etiquetas (`<text>...</text>`) y lo que comparten |
| `TokenClassifier.c` | Los tokens (con su línea y su archivo), las tablas de símbolos y palabras clave, y los errores con su sitio (`token_report`) |
| `Sugar.c` | Lo que se traduce token a token: `{a}`, desestructurar, `?.`, cuerpos sin llaves; marca `switch`/`case` |
| `modules/` | `!# include`, `import` y `connect`, `project.pz` y los plugins: `expand.c` recorre cada archivo; `info.c` guarda lo que se pregunta al terminar (`Modules.h`) |
| `Preprocessor.c` | Las demás directivas `!#` (`permission`, `define`, `charget`...) |
| `parsers/` | La gramática de Lemon: `tokens.yinc` (precedencias), `piece.y` y `markup.yinc`. Se juntan y se generan al compilar |
| `compiler/` | El bytecode que emite la gramática |

En `compiler/`, `compiler.h` dice qué hace falta de cada uno y qué parte del estado es suya:

| Archivo | Qué hace |
|---|---|
| `compiler.c` | `Parser.h`: compila un programa. Dueño del estado (`Compiler`) |
| `prescan.c`, `props.c` | Antes de compilar: qué función es cada una, flechas, exportadas, variables compartidas; props que un componente no tiene |
| `names.c`, `locals.c` | Avisos de nombres y `const`; locales por posición y closures |
| `functions.c`, `calls.c`, `values.c`, `loops.c`, `markup.c` | Lo que emite cada parte de la gramática |
| `link.c` | El bytecode final: tabla de funciones, cuerpos y líneas |
| `syntax.c` | Los errores de sintaxis, con una pista |

Las cabeceras de `include/` son lo que usan los demás; `compiler/compiler.h` y
`modules/internal.h`, solo sus carpetas. Al reorganizar algo aquí,
`tests/compiler/same_bytecode.py VIEJO NUEVO` dice si dos `kintsugictl` compilan igual.
