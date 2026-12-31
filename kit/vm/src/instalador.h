#ifndef KINTSUGI_INSTALADOR_H
#define KINTSUGI_INSTALADOR_H

// Lo que comparten los archivos de kintsugi-installer. Corre con root.

#include "demonio/acceso.h"
#include "demonio/rutas.h"

struct passwd;

/** Escribe el error y devuelve 1, para salir con él. */
int kinstalador_fallo(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

/** Quién lo pide: el que puso la contraseña. */
void kinstalador_quien(char* out, size_t size);
/** Desde ahora lo pide este ("remote.laptop": un administrador de otro equipo). */
void kinstalador_por(const char* quien);
/** ORDEN ARGUMENTO...: lo que hace el programa con sus argumentos. */
int  kinstalador_orden(int argc, char** argv);

// Los cambios que se piden desde otro equipo (instalador_remoto.c).
int  kinstalador_servir(const KRutas* r);
/** Las apps en la pantalla, como `usuario` (instalador_pantalla.c). */
int  kinstalador_pantalla(const KRutas* r, const char* usuario);
/** Las terminales de otros equipos; `demonio`, su usuario (instalador_terminales.c). */
int  kinstalador_terminales(const KRutas* r, const char* demonio);
/** La cuenta de Linux, si puede ser la de esas terminales; NULL con el motivo. */
const struct passwd* kinstalador_cuenta(const char* cuenta, char* err, size_t err_size);
/** El nombre del equipo de esta llave (el token, en base64), si vale ahora: firma, fecha y que siga guardada. */
bool kinstalador_llave(const KRutas* r, const char* b64, char nombre[KNOMBRE_MAX + 1], char* err, size_t err_size);
/** ¿Está encendido y es `nombre` administrador, según `a`? */
bool kinstalador_puede_administrar(const KAcceso* a, const char* nombre);

/** [PERMISO ALCANCE]..., con "-" para sin alcance. false: ya dijo por qué. */
bool kinstalador_permisos(int argc, char** argv, bool remoto, KPermiso out[KPERMISOS_MAX], size_t* n);

// access.json (instalador_acceso.c). false: ya dijeron por qué.
/** Lo abre con su candado, y mete a los que solo tienen un token. */
bool kinstalador_acceso_abrir(const KRutas* r, KAcceso* a);
bool kinstalador_acceso_guardar(const KRutas* r, KAcceso* a, const char* accion, const char* objetivo);
/** Las órdenes access-*. */
int  kinstalador_acceso(const KRutas* r, const char* orden, int argc, char** argv);

/** access-user-*: las cuentas de Linux (instalador_cuentas.c). */
int  kinstalador_cuentas(const KRutas* r, const char* orden, int argc, char** argv);
/** La contraseña de la orden que sigue. Si no se dice, se lee de la entrada. */
void kinstalador_clave(const char* clave);

/** access-share y access-unshare: las carpetas compartidas (instalador_carpetas.c). */
int  kinstalador_carpetas(const KRutas* r, const char* orden, int argc, char** argv);

/** plugin-remove: quita un plugin instalado (instalador_complementos.c). */
int  kinstalador_quitar_plugin(const KRutas* r, const char* nombre);

/** Las órdenes gateway-setup, gateway-renew, gateway-off y gateway-status (instalador_pasarela.c). */
int kinstalador_pasarela(const KRutas* r, const char* orden, int argc, char** argv);

#endif
