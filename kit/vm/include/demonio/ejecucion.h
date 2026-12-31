// Lo que hace falta del demonio al ejecutar un script en la sesión del
// usuario (no al administrarlo: eso son las órdenes del demonio de
// kintsugictl, ctl/daemon.pz):
//   - pedir los permisos que declara un script sin instalar (!# permission),
//     solo para esa ejecución;
//   - abrir una app instalada (!# app) con los permisos de su token;
//   - el agente de polkit en la terminal (pkttyagent), que usan también las
//     órdenes de administración (plugin daemon_admin).
// Lo usan kintsugictl (al ejecutar un .pz o `kintsugictl --app NAME`) y daemon_admin.
#ifndef KINTSUGI_DEMONIO_EJECUCION_H
#define KINTSUGI_DEMONIO_EJECUCION_H

#include <stdbool.h>
#include <stddef.h>
#include "directives.h"

// Lo que pide un script: permiso y alcance tal como se escribieron
// ("" sin alcance).
typedef struct {
    const char* permiso;
    const char* alcance;
} KPermisoPedido;

// Un módulo conectado (!# connect): su nombre y, si es por ruta, el .pz.
typedef struct {
    const char* modulo;
    const char* ruta;   // "" si se conecta por nombre
} KModuloConectado;

/** Espera máxima de una petición que puede preguntar a polkit (lo que tarde el usuario). */
#define KDEMONIO_ESPERA_AUT_MS 300000

/** Carpeta de datos de prueba (KINTSUGI_DATA): sin root ni pkexec. NULL si no. */
const char* kdemonio_datos_prueba(void);

/** pkttyagent: polkit preguntará la contraseña en esta terminal. No hace nada sin terminal. */
void kagente_iniciar(void);
void kagente_parar(void);

/**
 * Pide al demonio los permisos de un script sin instalar, solo para esta
 * ejecución (abre la sesión que usa después el plugin daemon). Muestra los
 * mensajes en stderr. Sin demonio avisa y devuelve true (el script corre y
 * las llamadas a daemon.* dan null). false si no se concedieron o si un
 * módulo conectado no está en marcha.
 */
bool kdemonio_pedir_permisos(const char* script, const KPermisoPedido* permisos, size_t n,
                             const KModuloConectado* modulos, size_t n_modulos);

/** Las directivas de un .pz: si es una app o un módulo. false si no se puede leer. */
bool kdemonio_leer_directivas(const char* pz, KDirectives* out);

/**
 * Una app instalada (!# app): pide al demonio sus permisos (polkit,
 * org.kintsugi.run), lee su .kbc y comprueba que es el que aprobó el
 * administrador. Devuelve el bytecode (malloc, en *len) y deja en ruta_pz la
 * ruta de su .pz (para los mensajes). NULL con el error ya mostrado.
 */
char* kdemonio_abrir_app(const char* nombre, size_t* len, char* ruta_pz, size_t ruta_size);

/** Cierra la sesión con el demonio y el agente de polkit (al salir). */
void kdemonio_fin(void);

#endif
