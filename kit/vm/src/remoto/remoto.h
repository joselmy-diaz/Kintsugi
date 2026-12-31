// Cliente de kintsugi-gateway en C: usar el demonio de otra máquina con un
// token remoto (kintsugictl remote add en esa máquina). Habla WebSocket
// (wss:// con TLS de OpenSSL; ws:// solo con 127.0.0.1, ::1 o localhost,
// por ejemplo con un túnel SSH) y manda las órdenes del protocolo del
// demonio, una por mensaje. Lo usan el plugin `daemon` (daemon.connect,
// KINTSUGI_REMOTE) y `kintsugictl remote check`.
//
// Sin DataCore: las respuestas son las líneas JSON tal cual (malloc).
// Una conexión no es para varios hilos a la vez: quien la comparte la
// protege con un candado.
//
// La primera vez, con un código: emparejar.h. Lo que se guarda: guardados.h.
#ifndef KINTSUGI_REMOTO_H
#define KINTSUGI_REMOTO_H

#include <stdbool.h>
#include <stddef.h>

#define KREMOTO_RESPUESTA_MAX (2u * 1024 * 1024)   // una línea del demonio (como la pasarela)

typedef struct KRemoto KRemoto;

/**
 * Conecta con la pasarela de `url` (ws[s]://HOST[:PUERTO][/RUTA]) y manda
 * el token. Devuelve la conexión si el demonio lo aceptó; si no, NULL con
 * err relleno. En *respuesta (si no es NULL) deja la respuesta del demonio
 * a `remote` (JSON: nombre, permisos, caducidad), también si lo negó.
 *
 * Certificados: solo el de `ca` (un .pem: el de una conexión guardada) o, si es
 * NULL, el de KINTSUGI_REMOTE_CA; sin ninguno de los dos, los del sistema. Con un
 * .pem vale también otro certificado de la misma clave: el renovado.
 */
KRemoto* kremoto_conectar(const char* url, const char* token, const char* ca, int timeout_ms, char** respuesta,
                          char* err, size_t err_size);

/**
 * Pide a ese equipo que renueve su certificado con la misma clave (hace falta el permiso
 * admin) y conecta con el nuevo. Es lo único que se puede hacer con uno caducado.
 */
bool kremoto_renovar(const char* url, const char* token, const char* ca, long long* caduca, char* err, size_t err_size);

/** Cuándo caduca el certificado del otro lado (segundos Unix); 0 sin TLS. */
long long kremoto_certificado_caduca(const KRemoto* r);

/** Manda una orden y espera su respuesta (la línea JSON, malloc). NULL si falla. */
char* kremoto_pedir(KRemoto* r, const char* linea, int timeout_ms, char* err, size_t err_size);

/**
 * Una terminal de ese equipo en la de este proceso, hasta que acabe la shell de allí (terminal.c). true y
 * su código, o false y por qué no se abrió o se cortó. Allí hace falta el permiso terminal.open.
 */
bool kremoto_terminal(KRemoto* r, int* codigo, char* err, size_t err_size);

/** ¿Sigue abierta? (false tras un cierre, un error o una respuesta que no llegó). */
bool kremoto_abierta(const KRemoto* r);

/** Cierra (manda el cierre de WebSocket si puede) y libera. NULL no hace nada. */
void kremoto_cerrar(KRemoto* r);

/** ¿Es una dirección que se puede usar? En err, por qué no. */
bool kremoto_url_valida(const char* url, char* err, size_t err_size);

#endif
