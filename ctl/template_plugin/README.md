# {{name}}

A plugin for Kintsugi, in C (guide: `docs/vm/SDK.md` of Kintsugi).

```js
!# import "{{name}}"
console.log({{name}}.greet("Ana"));          // Hello, Ana!
var text = await {{name}}.later(0.5);        // "done", half a second later
```

## Build

```sh
cmake -B build                  # add -DKintsugi_DIR=/path if Kintsugi is not installed
cmake --build build
ctest --test-dir build
cmake --install build           # next to the other plugins of that Kintsugi
```

Without installing it: `KINTSUGI_PLUGIN_PATH=build/plugins kintsugictl app.pz`.

## What is here

| File | What it is |
|---|---|
| `src/{{name}}.c` | The functions: each `KFN_FUN({{name}}_x)` is `{{name}}.x` in a script |
| `{{name}}.plugin` | Tells the compiler that the module exists |
| `tests/{{name}}_test.pz` | Its tests |
