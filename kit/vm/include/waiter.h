#ifndef WAITER_H
#define WAITER_H

/**
 * @file waiter.h
 * @brief Servicio de esperas (waiters): uno por proceso, compartido por todas
 * las VMs (en el demonio, por todos los scripts y módulos).
 *
 * Un waiter tiene tres funciones que corren en el hilo del servicio:
 *   - check(ctx):    ¿ya terminó? (no debe bloquear)
 *   - complete(ctx): crea el resultado (referencia nueva o KV_NULL)
 *   - cleanup(ctx):  libera ctx (se llama una sola vez)
 *
 * El servicio no sondea sin parar: duerme con poll() hasta el plazo más
 * cercano (deadline), hasta que un descriptor (fd) tenga datos o hasta que
 * alguien lo avise (waiter nuevo, cancelación, waiter_wake). Un waiter sin
 * plazo ni descriptor se revisa con espera creciente (1 ms .. max_poll_ms).
 *
 * Al terminar un waiter se avisa a quien espera: waiter_wait (bloqueante, sin
 * gastar CPU), la VM que lo espera con `await` (waiter_await_begin: queda
 * lista para seguir) y el gancho de waiter_set_done_hook (el scheduler).
 *
 * Propiedad entre hilos:
 *   - El estado del waiter (WaiterState) es memoria C con un contador
 *     atómico: lo comparten el hilo del servicio y el objeto que ve la VM.
 *   - La VM recibe un objeto TYPE_WAITER de su propio heap; el hilo del
 *     servicio nunca toca ese objeto ni su contador.
 *   - El resultado se guarda compartido (dc_share): cualquier VM lo puede leer.
 *   - Los waiters nuevos se pasan al hilo por una cola con mutex; el hilo es
 *     el único que mira la lista de pendientes.
 */

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "DataCore.h"

struct VM;

typedef bool   (*WaiterCheckFunc)(void* ctx);
typedef KValue (*WaiterCompleteFunc)(void* ctx);
typedef void   (*WaiterCleanupFunc)(void* ctx);

/** Cómo es un waiter. Los campos que no se usan, a cero. */
typedef struct {
    WaiterCheckFunc    check;      // obligatoria
    WaiterCompleteFunc complete;   // obligatoria
    WaiterCleanupFunc  cleanup;    // opcional: libera ctx
    void*              ctx;
    const char*        tag;        // nombre para depurar ("timer", "file"...)
    struct VM*         vm;         // VM dueña (cuenta en vm->pending_waiters)
    uint64_t           deadline_ns;// plazo (waiter_now_ns() + n): no se revisa antes
    bool               has_fd;     // revisar cuando fd tenga datos (poll POLLIN)
    int                fd;
    unsigned           max_poll_ms;// sin plazo ni fd: revisión más espaciada (0 = 50 ms)
    bool               wake_check; // revisar también cada vez que alguien llama a waiter_wake()
    bool               auto_await; // la VM la espera sola al volver de la función nativa
                                   // que la devuelve (el script recibe el resultado, sin await)
} WaiterSpec;

void waiter_system_init(void);
void waiter_system_shutdown(void);

/** Reloj monotónico en nanosegundos (para deadline_ns). */
uint64_t waiter_now_ns(void);

/**
 * Registra un waiter y lo pone en marcha. Devuelve el objeto TYPE_WAITER
 * (referencia nueva, heap del hilo que llama) o KV_NULL si no se pudo; en ese
 * caso se llama a cleanup(ctx) antes de volver, así que el que llama nunca
 * libera ctx.
 */
KValue waiter_start_spec(const WaiterSpec* spec);

/**
 * waiter_start_spec con lo que hace falta cuando el trabajo lo hace otro hilo,
 * que llama a waiter_wake() al terminar: se revisa entonces. El plazo de
 * `spec`, si lo hay, sigue valiendo.
 */
static inline KValue waiter_start_wake(struct VM* vm, WaiterSpec spec) {
    spec.vm = vm;
    spec.wake_check = true;
    spec.max_poll_ms = 1000;   // por si acaso
    return waiter_start_spec(&spec);
}

/** Lo mismo cuando avisa un descriptor: se revisa al tener datos. fd < 0: se revisa ya. */
static inline KValue waiter_start_fd(struct VM* vm, WaiterSpec spec, int fd) {
    spec.vm = vm;
    spec.has_fd = fd >= 0;
    spec.fd = fd;
    return waiter_start_spec(&spec);
}

bool        waiter_is_waiter(KValue v);
/** true si es un waiter con auto_await (la VM da su resultado al volver de la llamada). */
bool        waiter_is_auto(KValue v);
/** true cuando complete() ya corrió (o el waiter se canceló). */
bool        waiter_is_done(KValue waiter);
/** "pending", "done" o "cancelled" (NULL si no es un waiter). */
const char* waiter_status(KValue waiter);
/** Resultado compartido (referencia nueva) o KV_NULL si aún no terminó. */
KValue      waiter_result(KValue waiter);
/** Cancela: el servicio lo descarta sin llamar a complete(). Devuelve
 *  false si ya había terminado. */
bool        waiter_cancel(KValue waiter);

/**
 * Espera (bloqueando el hilo, sin gastar CPU) a que el waiter termine.
 * timeout_ms < 0: sin límite. Devuelve true si terminó con resultado (no
 * cancelado) dentro del plazo.
 */
bool        waiter_wait(KValue waiter, int timeout_ms);

/**
 * `await` sin bloquear: si el waiter sigue pendiente, lo marca como esperado
 * por `vm` (vm->awaiting = 1) y devuelve true: la VM se suspende y el
 * servicio pone vm->awaiting a 0 (y llama al gancho) cuando termine. Si ya
 * terminó, devuelve false y la VM sigue.
 */
bool        waiter_await_begin(KValue waiter, struct VM* vm);

/** La VM deja de esperar (se destruye suspendida en `await`): el servicio ya
 *  no le escribirá. */
void        waiter_await_abandon(KValue waiter, struct VM* vm);

/** Cancela los waiters pendientes de una VM y espera (como mucho
 *  timeout_ms) a que el servicio los suelte. Al terminar un script o antes
 *  de destruir su VM. */
void        waiter_cancel_owner(struct VM* vm, int timeout_ms);

/** Despierta el servicio para que revise ya (quien produce datos para un
 *  waiter desde otro hilo). */
void        waiter_wake(void);

/** Función a llamar (desde el hilo del servicio) cuando termina un waiter de
 *  una VM: el scheduler la usa para despertar a sus workers. NULL la quita. */
void        waiter_set_done_hook(void (*hook)(struct VM* vm));

bool waiter_has_pending(void);

typedef struct {
    int    active_count;      // Waiters activos
    int    completed_total;   // Total completados desde inicio
    size_t memory_used;       // Memoria usada estimada (bytes)
    double avg_wait_time;     // Tiempo promedio de espera (segundos)
} WaiterStats;

WaiterStats waiter_get_stats(void);


#endif // WAITER_H
