# Plugin main - Kintsugi VM

Funciones globales de los scripts: se registran directamente en `root`, sin
prefijo de módulo, y están siempre (no hace falta `!# import`). Usa el
sistema de auto-detección `kfn_*`.

## Funciones

### Esperas (se leen con `await`; ver `docs/lenguaje.md`)
- `wait(seconds?)` - Espera que termina pasados `seconds` (1 por defecto, con decimales); su resultado son esos segundos
- `check(waiter)` - `"pending"`, `"done"` o `"cancelled"`
- `result(waiter)` - El resultado si ya terminó; null si no
- `cancel(waiter)` - `true` si la canceló, `false` si ya había terminado
- `open_file(path)` - Lee un archivo sin bloquear; su resultado es el contenido, o null. Rutas relativas al script; no vale en el demonio

### Reloj y números
- `now()` - Segundos de `CLOCK_MONOTONIC`: el mismo reloj en todos los procesos (también en el demonio y en el de los fotogramas de una ventana)
- `time()` - Hora del reloj: segundos desde 1970 (con decimales)
- `date(t?, utc?)` - `{year, month, day, hour, minute, second, weekday, yearday}`
- `number(x)` - Texto a número (`"12"` → 12); null si no es un número

### El programa
- `type(x)` - `"null"`, `"boolean"`, `"number"`, `"string"`, `"array"`, `"object"`, `"function"` o `"waiter"`
- `env(name)` - Variable de entorno, o null. No vale en el demonio (sería el entorno de `kintsugid`)
- `args()` - Argumentos del script: `kintsugictl script.pz -- a b`, `kintsugiVm x.kbc -- a b` o `kintsugictl run APP a b` dan `["a", "b"]`
- `exit(code?)` - Termina el script con un código de 0 a 255 (0 por defecto). `kintsugictl` y `kintsugiVm` salen con él, la shell y las ventanas se cierran y en el demonio solo se para ese script. Vale dentro de funciones, `map` y eventos

## Cómo funciona `exit`

`kvm_exit` (`kintsugi_vm_api.h`) marca `vm->exit_requested` y para la VM.
Las llamadas anidadas (`vm_call`, `vm_task_resume`) no la vuelven a arrancar
ni ejecutan nada más, `vm_step` termina sin esperar a los waiters (se
cancelan al destruirla) y quien la ejecuta mira `kvm_exit_requested`.

## Estructura

```
main/
├── CMakeLists.txt
├── main.c                  # Funciones kfn_*
├── include/                # waiter_time.h, waiter_file.h
└── src/                    # waiter_time.c, waiter_file.c
```

## Uso

```javascript
var w = wait(0.5);
console.log(check(w), await w);        // pending 0.5
if (args().length == 0) {
    console.log("usage: kintsugictl script.pz -- NAME");
    exit(2);
}
console.log("hello", args()[0], "from", env("USER"));
```
