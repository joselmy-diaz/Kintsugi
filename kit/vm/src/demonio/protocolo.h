#ifndef KINTSUGI_DEMONIO_PROTOCOLO_H
#define KINTSUGI_DEMONIO_PROTOCOLO_H

// El protocolo del socket: conexiones, procesos conectados y órdenes. Todo lo
// de aquí es del hilo principal.
//
//   conexiones.c -> protocolo.c -> ordenes.c, procesos.c, remotas.c, emparejar.c -> respuestas.c

#include "demonio/acceso.h"
#include "demonio/codigo.h"
#include "interno.h"
#include "demonio/polkit.h"
#include <poll.h>

// ---------------------------------------------------------------------------
// Conexiones del socket y procesos con permisos temporales
// ---------------------------------------------------------------------------

typedef struct KProceso {
    pid_t    pid;
    uint64_t inicio;
    uid_t    uid;
    char     script[512];
    KPermiso permisos[KPERMISOS_MAX];
    size_t   n_permisos;
    // Pase para sus hijos (delegate): 32 bytes al azar en hexadecimal, o "".
    char     pase[65];
} KProceso;

typedef struct KTerminalD KTerminalD;   // terminales.c

typedef struct KConexionD {
    uint64_t id;
    int      fd;
    pid_t    pid;
    uid_t    uid;
    uint64_t inicio;
    char     script[512];
    char*    entrada;  size_t entrada_len;  size_t entrada_cap;
    char*    salida;   size_t salida_len;   size_t salida_cap;
    bool     cerrar;            // cerrar cuando se vacíe la salida...
    long long cerrar_ms;        // ...o al llegar esta hora, aunque no la lea (0: aún sin poner)
    bool     fin_entrada;       // el cliente cerró su lado de escritura
    unsigned aprobado;          // KAPR_*: lo que polkit ya aprobó en esta conexión
    bool     esperando_modulo;  // espera la respuesta de un módulo
    bool     pidiendo;          // esa respuesta es la de pair-request (peticiones.c)
    bool     esperando_ayudante; // espera un cambio (ayudante.c) o que se abra su terminal
    bool     abriendo_terminal;  // lo segundo
    KTerminalD* terminal;       // la suya, o NULL (terminales.c)
    struct KPeticion* pendiente; // la que espera a polkit
    // esperar CLAVE VERSION SEGUNDOS
    char     espera_clave[KCLAVE_MAX + 1];
    uint64_t espera_version;
    long long espera_limite_ms; // 0: no espera
    // seguir NOMBRE
    char     seguir[KNOMBRE_MAX + 1];
    bool     siguiendo;
    uint64_t seguir_total;
    // límite de peticiones por segundo (aparte las de módulos: ver protocolo.c)
    time_t   segundo;
    int      peticiones;
    int      peticiones_modulo;
    size_t   ordenes;           // cuántas llegaron (remote tiene que ser la primera)
    // Conexión remota (llega por kintsugi-gateway con `remote TOKEN`): sus
    // permisos son los del token y nada más.
    bool     remota;
    KTokenRemoto remoto;
    uint64_t remoto_acceso;     // la versión de access.json con que se miró (accesos.c)
    time_t   remoto_desde;
    KQuien*  remoto_quien;      // el de sus llamadas a módulos, mientras no cambien sus permisos
    char*    remoto_token;      // en base64, para el ayudante (ayudante.c)
    char*    remoto_cuerpo;     // el cuerpo del token (para ver si sigue guardado)
    struct timespec remoto_mtime;   // del archivo guardado al comprobarlo
    time_t   remoto_visto;      // última comprobación del archivo
} KConexionD;

// ---------------------------------------------------------------------------
// Órdenes
// ---------------------------------------------------------------------------

#define KARGS_MAX 130

// Una línea del cliente, partida una sola vez: lo que se autoriza es lo mismo
// que después se ejecuta.
typedef struct KPeticion {
    const struct KOrden* orden;   // NULL: no existe
    const char* linea;            // entera, sin los espacios de delante
    char*  partes;                // la copia que cortan los argv
    int    argc;                  // con el nombre de la orden
    char*  argv[KARGS_MAX];       // NULL desde argc
} KPeticion;

/** La línea desde el argumento i, tal como se escribió; NULL si no lo hay. */
const char* kpeticion_resto(const KPeticion* p, int i);

// Lo que se pregunta a polkit. Sin acción no se pregunta.
typedef struct {
    const char* accion;           // KACCION_*
    const char* script;           // quién pide; NULL: el de la conexión
    JsonBuf     texto;            // los permisos que se conceden
} KPregunta;

// Autorizaciones que valen para el resto de la conexión.
#define KAPR_VER     1u
#define KAPR_MEMORIA 2u

typedef struct KOrden {
    const char* nombre;
    void (*ejecutar)(KConexionD* c, const KPeticion* p);
    // Antes de mirar permisos: false si está mal escrita (ya respondió). Las
    // que piden permisos dejan en q qué preguntar.
    bool (*revisar)(KConexionD* c, const KPeticion* p, KPregunta* q);
    // Qué hace falta (NULL los tres: nada). Se ejecuta con el permiso sobre
    // argv[objetivo] ("*" si es 0 o no está) o si polkit aprueba la acción.
    const char* permiso;
    int         objetivo;
    const char* accion;           // NULL: sin el permiso no se pregunta, es un error
    const char* verbo;            // para ese error: "read" -> has no permission to read "x"
    unsigned    aprobada;         // KAPR_*: con una de estas ya aprobada, tampoco se pregunta
    bool        remota;           // la puede pedir una conexión remota
    bool        de_modulo;        // tiene su propio límite por segundo
    bool        de_pasarela;      // la primera orden de una conexión de la pasarela: lo comprueba ella
    bool        secreta;          // la línea lleva un código o un token: se borra al soltarla
} KOrden;

// respuestas (respuestas.c)
/** Manda una línea entera (JSON). */
void kconexion_responder(KConexionD* c, const char* json);
void kresponder_error(KConexionD* c, const char* codigo, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
/** {"version":1,"ok":true EXTRA}: `extra` es ,"clave":valor... o NULL. */
void kresponder_ok(KConexionD* c, const char* extra);
/** Lo mismo por partes: abre el objeto; al enviarlo, se cierra y se libera. */
void krespuesta_abrir(JsonBuf* b);
void krespuesta_enviar(KConexionD* c, JsonBuf* b);
void kresponder_llamada(KConexionD* c, const KLlamada* ll);
void kprotocolo_escribir(KConexionD* c);

// permisos de los procesos (procesos.c)
/** ¿Puede esta conexión? Es la única comprobación: token remoto, root o permisos del proceso. */
bool kconexion_puede(const KConexionD* c, const char* permiso, const char* objetivo);
/** El espacio propio del proceso (tmp.PID) si la clave es suya, o NULL. Una conexión remota no tiene. */
const char* kproceso_espacio(const KConexionD* c, const char* clave, char* dueno, size_t size);
void kproceso_soltar(pid_t pid, uint64_t inicio);
void kprocesos_json(JsonBuf* b);
bool korden_request_revisar(KConexionD* c, const KPeticion* p, KPregunta* q);
void korden_request(KConexionD* c, const KPeticion* p);
bool korden_run_revisar(KConexionD* c, const KPeticion* p, KPregunta* q);
void korden_run(KConexionD* c, const KPeticion* p);
void korden_delegate(KConexionD* c, const KPeticion* p);
void korden_inherit(KConexionD* c, const KPeticion* p);

// órdenes (ordenes.c)
void korden_hello(KConexionD* c, const KPeticion* p);
void korden_status(KConexionD* c, const KPeticion* p);
void korden_system(KConexionD* c, const KPeticion* p);
void korden_logs(KConexionD* c, const KPeticion* p);
void korden_follow(KConexionD* c, const KPeticion* p);
void korden_permissions(KConexionD* c, const KPeticion* p);
bool korden_script_revisar(KConexionD* c, const KPeticion* p, KPregunta* q);
void korden_control(KConexionD* c, const KPeticion* p);    // start, stop y reload
void korden_shutdown(KConexionD* c, const KPeticion* p);
bool korden_clave_revisar(KConexionD* c, const KPeticion* p, KPregunta* q);
void korden_read(KConexionD* c, const KPeticion* p);
void korden_write(KConexionD* c, const KPeticion* p);
void korden_delete(KConexionD* c, const KPeticion* p);
void korden_wait(KConexionD* c, const KPeticion* p);
void korden_modules(KConexionD* c, const KPeticion* p);
bool korden_modulo_revisar(KConexionD* c, const KPeticion* p, KPregunta* q);
void korden_module_get(KConexionD* c, const KPeticion* p);
void korden_module_call(KConexionD* c, const KPeticion* p);
void korden_memory(KConexionD* c, const KPeticion* p);
void korden_memory_get(KConexionD* c, const KPeticion* p);
void korden_memory_set(KConexionD* c, const KPeticion* p);
/** Responde a un `wait` que ya terminó; false si sigue esperando (o no espera). */
bool korden_wait_terminar(KConexionD* c, long long ahora);
/** Manda a quien hizo `follow` las líneas nuevas. */
void korden_follow_seguir(KConexionD* c);

// conexiones remotas (remotas.c)
/** ¿Sigue valiendo su token? Si no, responde y la cierra. */
bool kremota_mismo(const KConexionD* c, const char* nombre);   // ¿es una conexión de ese equipo?
bool kremota_vigente(KConexionD* c);
/** Lo que pidió y aún está en cola en un módulo ya no se hace. */
void kremota_caducar(KConexionD* c);
/**
 * ¿Viene `orden` de la pasarela y es la primera de su conexión? Si no, responde
 * (y, si llega tarde, cierra).
 */
bool kremota_de_pasarela(KConexionD* c, const char* orden);
/**
 * Comprueba un token remoto (en base64): su firma, que no haya caducado y que
 * siga guardado. NULL si vale; si no, el código del error y su mensaje en err.
 * cuerpo y mtime (los dos o ninguno): lo guardado, para volver a mirarlo; el que
 * llama hace free.
 */
const char* kremota_token(const char* token_b64, KTokenRemoto* t, char** cuerpo, struct timespec* mtime,
                          char* err, size_t err_size);
/** Los que están conectados: [{"name","since","connections"}]. */
void korden_people(KConexionD* c, const KPeticion* p);
/** `audit [N]`: las últimas líneas de audit.log. */
void korden_audit(KConexionD* c, const KPeticion* p);
/** Quién es esta conexión, para un módulo o para el registro. El que llama lo suelta. */
KQuien* kconexion_quien(KConexionD* c);
/** Anota lo que pidió esta conexión. */
bool kconexion_auditar(const KConexionD* c, const char* accion, const char* objetivo, bool hecho, const char* motivo);

// access.json (accesos.c)
/** Sube cada vez que cambia; lo vuelve a leer si hace falta. */
uint64_t kaccesos_version(void);
/** Pone en `t` lo que puede ahora. NULL, o el código del error con su mensaje. */
const char* kaccesos_aplicar(KTokenRemoto* t, char* err, size_t err_size);
void kaccesos_soltar(void);
/** Los equipos, los grupos y las carpetas. cambios: si hay quien los cambie desde otro equipo. */
void kaccesos_json(JsonBuf* b, bool cambios);
/** Las cuentas de Linux de este equipo (cuentas.h). */
void kaccesos_cuentas_json(JsonBuf* b);
/** Cómo se llama este equipo (el de host si no se eligió otro). Del hilo principal. */
void kaccesos_equipo(char out[KACCESO_EQUIPO_MAX]);
/** La cuenta de las terminales, o "" si no se abren. */
const char* kaccesos_terminal(void);
// Las carpetas compartidas. Desde cualquier hilo.
/** La compartida que contiene `ruta`; false si ninguna. */
bool   kaccesos_carpeta(const char* ruta, KCompartida* out);
size_t kaccesos_carpetas(KCompartida out[KACCESO_CARPETAS_MAX]);

/** `remote TOKEN`, que tiene que ser la primera orden. */
void korden_remote(KConexionD* c, const KPeticion* p);

// administrar desde otro equipo (ayudante.c)
/** Lanza el proceso que hace los cambios como root, si está encendido. Antes de bajar de usuario. */
void kayudante_iniciar(void);
/** Lanza `kintsugi-installer ORDEN [ARGUMENTO]` con un socket en su descriptor 3; devuelve el otro lado, o -1. */
int  kayudante_lanzar(const char* orden, const char* argumento, pid_t* pid);
int  kayudante_fd(void);                        // para poll; -1: no hay
void kayudante_leer(void);
void kayudante_cerrar(void);
/** `admin access|people|audit|change`, de una conexión remota con el permiso admin. */
void korden_admin(KConexionD* c, const KPeticion* p);

// apps en la pantalla (pantalla.c)
/** Lanza su ayudante, si está encendido. Antes de bajar de usuario. */
void kpantalla_iniciar(void);
int  kpantalla_fd(void);                        // para poll; -1: no hay
void kpantalla_leer(void);
void kpantalla_cerrar(void);
/** ¿Es este proceso la app que se puso en la pantalla? */
bool kpantalla_es(pid_t pid, uint64_t inicio, const char* app);

// una terminal para otro equipo (terminales.c)
/** Lanza su ayudante, si está encendido. Antes de bajar de usuario. */
void kterminales_iniciar(void);
int  kterminales_fd(void);                      // para poll; -1: no hay
void kterminales_leer(void);
void kterminales_cerrar(void);
/** Lo que hay que esperar de la terminal de esta conexión (fd -1: nada), y atenderlo. */
struct pollfd kterminal_poll(const KConexionD* c);
void kterminal_evento(int fd);
/** La cierra ya, si tiene. */
void kterminal_soltar(KConexionD* c);
/** ¿Puede seguir abierta la que tiene? (true si no tiene) */
bool kterminal_permitida(const KConexionD* c);
/** `terminal open|write|resize`, de una conexión remota con terminal.open. */
void korden_terminal(KConexionD* c, const KPeticion* p);

// emparejar con un código (emparejar.c)
/** `pair-open CODE SECONDS TOKEN`: el código da ese token una vez. */
void korden_pair_open(KConexionD* c, const KPeticion* p);
/** `pair FP NONCE PROOF`, de la pasarela: el token, si la prueba es de un código abierto. */
void korden_pair(KConexionD* c, const KPeticion* p);
/** Suelta los códigos que caducaron (todos: true). */
void kemparejar_revisar(bool todos);
/** Suelta los de un token que se quitó o caducó. Lee sus archivos: una vez por segundo. */
void kemparejar_revisar_tokens(void);
/** Un código al azar, sin guiones. */
bool kemparejar_codigo(char out[KCODIGO_LARGO + 1]);
/** Abre un código para ese token. `pide`: cómo se llama el equipo que lo pidió, o NULL. false: no hay sitio o memoria. */
bool kemparejar_abrir(const char* codigo, const char* token, const char* nombre, int segundos, const char* pide);
/** Cómo dice llamarse el equipo de ese token (nombres.c), o "". Del hilo principal. */
const char* knombres_de(const char* token);
/** Lo guarda; "": se olvida. */
void knombres_poner(const char* token, const char* equipo);
void knombres_soltar(void);
void korden_pair_names(KConexionD* c, const KPeticion* p);
/** ¿Hay alguno abierto? (`peticion`: de los que pidió otro equipo) */
bool kemparejar_abierto(bool peticion);
void kemparejar_cancelar_peticion(void);

// emparejar porque lo pide otro equipo (peticiones.c)
/** `pair-offer [MODULE [TOKEN]]`: deja un token para quien lo pida, o dice los que hay. */
void korden_pair_offer(KConexionD* c, const KPeticion* p);
/** `pairing`, de la pasarela: si hay algo por lo que anunciar este equipo. */
void korden_pairing(KConexionD* c, const KPeticion* p);
/** `pair-request NAME HOST`, de la pasarela: el módulo enseña un código. */
void korden_pair_request(KConexionD* c, const KPeticion* p);
/** El módulo ya dijo si lo enseña. */
void kpeticion_contestar(KConexionD* c, const KLlamada* ll);
/** Ese token ya se dio. */
void kpeticiones_gastar(const char* token);
/** El código de la petición ya no vale: el módulo deja de enseñarlo. */
void kpeticiones_acabada(void);
void kpeticiones_soltar(void);

// despacho (protocolo.c)
/** Procesa las líneas completas que haya, hasta que una tenga que esperar. */
void kprotocolo_atender(KConexionD* c);
/** Lo que contestó polkit. */
void kprotocolo_resultados_aut(void);
/** Al terminar: los resultados que lleguen tarde. */
void kprotocolo_descartar_aut(void);
void kpeticion_liberar(KPeticion* p);

// el socket y sus conexiones (conexiones.c)
bool kprotocolo_iniciar(void);
void kprotocolo_aceptar(void);
/** El socket que escucha, o -1 mientras no se pueda aceptar a nadie más. */
int  kprotocolo_escucha(void);
void kprotocolo_leer(KConexionD* c);
void kprotocolo_entregar_modulos(void);         // respuestas de los módulos
void kprotocolo_revisar(void);                  // esperas, seguir, cierres
void kprotocolo_cerrar_todo(void);

#endif
