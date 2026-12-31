#ifndef KINTSUGI_DEMONIO_SISTEMA_H
#define KINTSUGI_DEMONIO_SISTEMA_H

// Cómo está el equipo, solo para mirar (permiso system.view): daemon.system y la orden `system`.
// Lo lee el usuario del demonio, sin root: lo que Linux no le deja ver, no sale, y se dice.

#include <stdbool.h>
#include <stddef.h>
#include "utils/json.h"

#define KSISTEMA_PROCESOS 300            // los que más memoria usan: caben en un mensaje
#define KSISTEMA_SERVICIOS 300
#define KSISTEMA_NUCLEOS 256

/** "summary", "processes" o "services". */
bool ksistema_vale(const char* que);

/**
 * summary:   {hostname,system,kernel,uptime_s,cpus,load:[1,5,15 min],memory:{total,available},
 *             swap:{total,free},disks:[{path,device,type,size,free}],cpu:{busy_s,total_s},
 *             cores:[{id,busy_s,total_s,mhz,max_mhz}],network:{received,sent}}     (tamaños en bytes; cpu y network, desde que se encendió)
 * processes: {total,partial,cpus,uptime_s,items:[{pid,name,user,state,threads,memory,cpu_s}]}
 *            partial: el sistema solo enseña los propios (hidepid). Sin la línea de órdenes: puede
 *            llevar contraseñas.
 * services:  {manager,partial,items:[{name,description,state,enabled}]}
 *            state: "running", "stopped", "failed"... o null si solo se lo dicen a root (dinit).
 *
 * `raiz`: "" salvo en las pruebas, que ponen la carpeta de un sistema de mentira.
 */
bool ksistema_json(const char* que, const char* raiz, JsonBuf* b, char* err, size_t err_size);

/** Los de systemd, por D-Bus (sistema_systemd.c): añade los elementos de `items`. */
bool ksistema_systemd(JsonBuf* b, bool* faltan, char* err, size_t err_size);

/** Texto del sistema como JSON: lo que no es ASCII imprimible sale como '?'. */
void ksistema_texto(JsonBuf* b, const char* texto);

#endif
