#ifndef PARENT_WATCH_H
#define PARENT_WATCH_H

/**
 * Un proceso de vm.run no sobrevive a quien lo lanzó: su límite de tiempo lo
 * vigila el padre, así que si al padre lo matan nadie lo pararía. Si
 * KINTSUGI_RUN_CHILD trae el PID del padre, un hilo espera a que termine y
 * entonces mata el grupo de este proceso. Llamar antes de crear otros hilos.
 */
void parent_watch_start(void);

#endif
