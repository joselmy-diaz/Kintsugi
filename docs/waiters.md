# Plugins y waiters

Cómo se escribe un plugin, con todo lo que da el SDK: `docs/vm/SDK.md`.

## Función de plugin

```c
#include "kintsugi_sdk.h"

KFN_PLUGIN_NAME("mio");          // declara también la versión del SDK
KFN_PLUGIN_VERSION("1.0.0");

KFN_ARGS(mio_hola) {             // spec de argumentos (firma y parseo)
    Args* a = argsNew(1);
    argAdd(a, "nombre", ARG_STR, dc_string_new("mundo"));   // Args se queda la referencia
    return a;
}

KFN_FUN(mio_hola) {              // KValue kfn_mio_hola(KContext* ctx, KValue args, KValue self)
    Args* a = kfn_mio_hola_args();
    if (!argsParse(a, args)) { LOG_ERROR("mio.hola: %s", a->err); argsFree(a); return KV_NULL; }
    printf("hola, %s\n", dc_string_chars(argNamed(a, "nombre")));   // prestado
    argsFree(a);
    return dc_string_new("ok");                                     // referencia nueva
}
```

Reglas:

- `args` y `self` son prestados: no se hace `dc_release` de ellos.
- Lo que se devuelve es una referencia nueva (o `KV_NULL`).
- `ctx->vm` es la VM que llama; `kctx_globals(ctx)` su contexto global.
- Un valor que se guarda entre llamadas o pasa a otro hilo se guarda con
  `dc_share()` o se manda por un canal.

## Waiter

Una espera que un script recibe y lee con `await` (ver
[esperas](lenguaje.md#esperas-await)). La revisa el **servicio de esperas**
(`kit/vm/src/waiter.c`): uno por proceso, compartido por todas las VMs (en el
demonio, por todos los scripts y módulos).

```c
#include "waiter_easy.h"

BEGIN_WAITER_CONTEXT(MiWaiter)
    uint64_t deadline;
END_WAITER_CONTEXT(MiWaiter)

WAITER_CHECK(MiWaiter) {                     // hilo del servicio, no debe bloquear
    return waiter_now_ns() >= ctx->deadline;
}

WAITER_COMPLETE(MiWaiter) {                  // crea el resultado (referencia nueva)
    return kv_int(1);
}

WAITER_DEFAULT_CLEANUP(MiWaiter)             // o WAITER_CLEANUP(MiWaiter) { ... }

KFN_FUN(mio_esperar) {
    MiWaiterContext* c = WAITER_NEW_CONTEXT(MiWaiter);
    if (!c) return KV_NULL;
    c->deadline = waiter_now_ns() + 2000000000ull;       // 2 s
    WaiterSpec spec = WAITER_SPEC(MiWaiter, c, "mio");
    spec.vm = kctx_vm(ctx);                  // la VM dueña (se cancela al terminar su script)
    spec.deadline_ns = c->deadline;          // el servicio no lo revisa antes
    return waiter_start_spec(&spec);         // el waiter se queda el contexto (aunque falle)
}
```

Cuándo revisa el servicio cada waiter (`WaiterSpec`):

| Campo | El servicio revisa `check`... |
|---|---|
| `deadline_ns` | al llegar el plazo (`waiter_now_ns()` + n), no antes |
| `has_fd` + `fd` | cuando el descriptor tiene datos (`poll`), y cada 1 s por si acaso |
| ninguno | con espera creciente: 1 ms, 2 ms, 4 ms... hasta `max_poll_ms` (50 ms) |
| `wake_check` | además, cada vez que alguien llama a `waiter_wake()` |

Quien produce los datos desde otro hilo llama a `waiter_wake()`: así un
waiter con `wake_check` se revisa enseguida aunque tenga un plazo (el
demonio lo llama al cambiar el estado global, para `daemon.wait`).

Con `auto_await`, el script no ve la espera: al volver de la función nativa
que la devolvió, la VM espera ella misma y deja el resultado (como si
llevara `await`). Así es `daemon.wait`. 
Dos atajos de `waiter_start_spec` para lo más común: `waiter_start_wake(vm, spec)`, si
avisa otro hilo con `waiter_wake()`, y `waiter_start_fd(vm, spec, fd)`, si avisa un
descriptor (con `fd < 0` se revisa ya). El plazo de `spec`, si lo tiene, sigue valiendo.

Para consultar un waiter desde el programa o desde otro plugin:

| Función | Qué hace |
|---|---|
| `waiter_is_done(w)` | `true` cuando terminó o se canceló |
| `waiter_status(w)` | `"pending"`, `"done"` o `"cancelled"` |
| `waiter_result(w)` | resultado compartido (referencia nueva) o `KV_NULL` |
| `waiter_wait(w, ms)` | espera bloqueando el hilo, sin gastar CPU (`ms < 0`: sin límite) |
| `waiter_cancel(w)` | lo descarta sin llamar a `complete`; `false` si ya terminó |
| `waiter_cancel_owner(vm, ms)` | cancela los de una VM (al terminar su script; `vm_destroy` lo hace) |

## `await` y el scheduler

- `OP_AWAIT` (`executor.c`): si el valor es un waiter pendiente y la VM corre
  en el scheduler (`vm_step`, `can_suspend`), `waiter_await_begin` marca la VM
  (`vm->awaiting = 1`) y la VM devuelve `VM_STEP_WAITING`: el worker queda
  libre. Al terminar el waiter, el servicio pone `awaiting` a 0 y llama al
  gancho (`waiter_set_done_hook`), que despierta a los workers; uno la retoma
  y el mismo `AWAIT` se vuelve a ejecutar, ya con el resultado.
- Sin scheduler (`vm_run`, el cliente) o dentro de una llamada anidada
  (`vm_call` desde código nativo), `await` usa `waiter_wait`.
- Una espera automática (`auto_await`) hace lo mismo tras `OP_CALL`: la VM
  se suspende ya pasada la llamada (`vm->await_call`) y, al seguir,
  `vm_execute_run` cambia el waiter de la cima de la pila por su resultado.
- Tareas (`vm_call_task`, para los eventos de Trama): en una llamada
  anidada cuya base es `vm->task_base`, `await` no bloquea: la función se
  para (`task_yield`), `vm_call_task` se lleva su parte de la pila, marcos y
  locales (`VmTask`, con posiciones relativas) y deja la VM como antes de
  la llamada. `vm_task_resume` la vuelve a poner encima de la pila que haya
  y sigue. Un `await` dentro de otra llamada nativa (un `map`) espera en el
  sitio.
- Una VM que se destruye mientras espera llama a `waiter_await_abandon`: el
  aviso y el abandono toman el mismo candado, así que el servicio nunca
  escribe en una VM liberada.

## Cómo funciona entre hilos

- El estado del waiter es memoria C con un contador atómico, compartido por el
  objeto `TYPE_WAITER` (heap de la VM) y el hilo del servicio, que nunca toca
  el objeto de la VM.
- Los waiters nuevos (y las cancelaciones por VM) entran por una cola con
  mutex y despiertan al servicio con un `eventfd`; solo el servicio recorre la
  lista de pendientes. Duerme en `poll()` hasta el plazo más cercano, un
  descriptor con datos o un aviso: sin waiters pendientes no gasta CPU.
- El resultado se crea en el hilo del servicio y se guarda con `dc_share()`,
  así que cualquier VM puede leerlo.
- `waiter_system_shutdown()` descarta los pendientes y llama a su cleanup.
- Pruebas: `kit/vm/tests/test_waiter.c` (4 hilos × 32 waiters, cancelación,
  apagado, plazo sin gastar CPU, descriptores, await y cancelar por VM; ASan y
  TSan), `tests/lenguaje/waiters.pz`, `TramaScriptView` (un `onClick` con
  `await` y una espera automática) y, en `tests/demonio/run.sh`,
  scripts instalados que esperan con `await` (`sleeper.pz`) y con
  `daemon.wait` (`watcher.pz`).
