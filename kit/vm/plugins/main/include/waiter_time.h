#ifndef MAIN_WAITER_TIME_H
#define MAIN_WAITER_TIME_H

#include "DataCore.h"

struct VM;

// Esperas de tiempo y operaciones sobre cualquier waiter (plugin main).
// Todas devuelven una referencia nueva.

/** wait(seconds): waiter que termina pasados `seconds` (con decimales); su
 *  resultado son esos segundos. */
KValue main_wait_start(struct VM* vm, double seconds);
/** check(w): "pending", "done" o "cancelled"; null si no es un waiter. */
KValue main_wait_status(KValue waiter);
/** result(w): el resultado si ya terminó; null si no. */
KValue main_wait_result(KValue waiter);
/** wait_for(w, timeout): espera bloqueando (sin gastar CPU); timeout < 0 sin
 *  límite. El resultado, o null (cancelado o plazo vencido). */
KValue main_wait_block(KValue waiter, double timeout_seconds);
/** cancel(w): true si lo canceló, false si ya había terminado. */
KValue main_wait_cancel(KValue waiter);

#endif // MAIN_WAITER_TIME_H
