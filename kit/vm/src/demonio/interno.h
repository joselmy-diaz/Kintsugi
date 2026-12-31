#ifndef KINTSUGI_DEMONIO_INTERNO_H
#define KINTSUGI_DEMONIO_INTERNO_H

// Piezas internas del demonio, compartidas por sus archivos. Lo que no lleva candado solo lo toca el hilo principal.

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>
#include "quien.h"
#include "demonio/demonio.h"
#include "demonio/rutas.h"
#include "demonio/token.h"
#include "directives.h"
#include "utils/json.h"

struct VM;

// ---------------------------------------------------------------------------
// Arranque (main.c)
// ---------------------------------------------------------------------------

typedef struct {
    KRutas      rutas;
    const char* usuario;          // con root: bajar a este usuario (kintsugi)
    const char* permisos_prueba;  // "yes", "no", "requests" u "once" sin polkit (solo con --data)
    long        pasarela_uid;     // uid de kintsugi-gateway (--gateway-user o gateway.conf); -1: sin conexiones remotas
} KDemonioOpciones;

/** Arranca el demonio y vuelve cuando se detiene. Código de salida. */
int  kdemonio_main(const KDemonioOpciones* opciones);
/** Pide que se detenga (se puede llamar desde un manejador de señal). */
void kdemonio_parar(void);
/** Pone (o quita) una app instalada en la pantalla y espera a que esté. Desde el hilo de un módulo (pantalla.c). */
bool kpantalla_cambiar(bool mostrar, const char* app, char* err, size_t err_size);
/** {"enabled","showing","busy","error"} */
void kpantalla_json(const char* app, JsonBuf* b);
/** Las funciones que el plugin `daemon` usa a través del puente (puente_scripts.c). */
extern const KDemonioLocal kdemonio_local;

// ---------------------------------------------------------------------------
// Registro: las últimas líneas de un script (o del demonio)
// ---------------------------------------------------------------------------

#define KREG_LINEAS 200
#define KREG_LINEA_MAX 1024

typedef struct {
    char*    lineas[KREG_LINEAS];
    size_t   inicio;          // posición de la más antigua
    size_t   n;
    uint64_t total;           // líneas escritas desde el principio
    char     parcial[KREG_LINEA_MAX];
    size_t   parcial_len;
} KRegistro;

// ---------------------------------------------------------------------------
// Scripts instalados
// ---------------------------------------------------------------------------

typedef enum {
    KS_EJECUTANDO = 0,
    KS_ESPERANDO,
    KS_TERMINADO,
    KS_ERROR,
    KS_DETENIDO,
    KS_TOKEN_NO_VALIDO,
    KS_SIRVIENDO,        // módulo: terminó su código y atiende llamadas
    KS_APP,              // !# app: no corre en el demonio (kintsugictl run NOMBRE)
} KScriptEstado;

// ---------------------------------------------------------------------------
// Módulos (docs/implementation/modulos-vm.md)
// ---------------------------------------------------------------------------

#define KEXPORT_MAX KDIRECTIVES_NAME_MAX   // largo de un nombre exportado
#define KMODULO_COLA_MAX 256
#define KMODULO_LIMITE_MS 5000    // tiempo máximo de una llamada
#define KMODULO_VALOR_MAX (64u * 1024)

// KLL_MEM_*: leer o cambiar una variable global cualquiera (memoria.c),
// también de un script que no exporta nada; nombre "" = todas.
typedef enum { KLL_LEER = 0, KLL_LLAMAR, KLL_MEM_LEER, KLL_MEM_PONER } KLlamadaTipo;

// Una petición a un módulo. La crea quien pide (el plugin o una conexión);
// el hilo del módulo la atiende y la entrega.
typedef struct KLlamada {
    struct KLlamada* sig;
    KLlamadaTipo tipo;
    char     modulo[KNOMBRE_MAX + 1];
    char     nombre[KEXPORT_MAX];
    char*    args_json;          // LLAMAR: arreglo JSON (puede ser NULL); MEM_PONER: el valor
    bool     sin_contar;         // una mirada (editor): no suma a `calls`
    // resultado
    bool     ok;
    char     codigo[24];         // not_found, not_module, not_running, not_exported...
    char     error[300];
    char*    valor_json;
    // entrega: a una conexión (id > 0) o a quien espera (local)
    KQuien*  quien;              // quien llama (LLAMAR), o NULL
    uint64_t conexion;
    pthread_mutex_t mx;
    pthread_cond_t  cv;
    bool     hecha;
    atomic_int refs;
} KLlamada;

typedef struct {
    KDirectives declara;                  // lo que dice su .pz: !# app, !# module, !# export
    // mientras sirve (hilo propio)
    pthread_t hilo;
    bool     hilo_vivo;                   // solo el hilo principal
    pthread_mutex_t mx;                   // cola y parar
    pthread_cond_t  cv;
    KLlamada* cola;
    KLlamada* cola_fin;
    size_t   en_cola;
    bool     parar;
    bool     sirviendo;                   // con mx
    _Atomic bool cortar;                  // corta la llamada en curso
    atomic_ullong llamadas;               // atendidas
    atomic_ullong entregadas;             // respuestas ya entregadas (encargos.c)
    char*    datos_json;                  // últimos datos guardados (hilo del módulo)
    KQuien*  quien;                       // de la llamada en curso (solo el hilo del módulo)
    bool     sin_guardar;                 // los del disco no se leyeron ni se apartaron: no pisarlos
    // Vista para leer sin esperar a la cola (con mx): el JSON de cada variable
    // exportada tras la última llamada. Sin las funciones ni lo muy grande.
    struct {
        char  nombre[KEXPORT_MAX];
        char* json;
    } vista[KDIRECTIVES_EXPORTS_MAX];
    size_t   n_vista;
} KModulo;

typedef struct KScript {
    char           nombre[KNOMBRE_MAX + 1];
    struct VM*     vm;                // NULL si no se está ejecutando
    KToken         token;
    bool           token_ok;
    char           motivo[256];       // por qué el token no vale
    KScriptEstado  estado;
    time_t         inicio;
    int            reinicios;
    time_t         proximo_reinicio;  // 0: ninguno
    char           ultimo_error[256];
    bool           hubo_error;        // en la ejecución actual
    _Atomic bool   parando;           // para cortar daemon.wait
    KRegistro      registro;
    KModulo        modulo;
    // Módulo al que espera ahora (una llamada síncrona en curso), o "".
    // Con D.lock. Sirve para ver círculos (a → b → a) antes de encolar.
    char           llamando_a[KNOMBRE_MAX + 1];
} KScript;

// ---------------------------------------------------------------------------
// Estado del demonio
// ---------------------------------------------------------------------------

typedef struct {
    KDemonioOpciones op;
    time_t   arranque;
    int      despertar[2];      // tubería: señales y avisos de otros hilos
    int      aut[2];            // tubería: resultados de polkit
    int      ino_fd;
    int      srv_fd;
    atomic_bool parar;
    atomic_bool recargar_todo;
    FILE*    log;               // registro del demonio (archivo)

    pthread_mutex_t lock;       // scripts y registros
    KScript** scripts;
    size_t   n_scripts;
    KRegistro registro;         // del demonio

    struct VM** zombis;         // VMs detenidas que aún tienen waiters
    size_t   n_zombis;

    struct KConexionD** conexiones;   // protocolo.h
    size_t   n_conexiones;
    uint64_t siguiente_id;
    struct KProceso** procesos;
    size_t   n_procesos;
} KDemonio;

// estado compartido (estado.c)
extern KDemonio D;

long long kahora_ms(void);
void kdemonio_avisar(void);     // despierta el bucle principal
const char* kscript_estado_texto(KScriptEstado e);
KScript* kscript_buscar(const char* nombre);   // con D.lock puesto
KScript* kscript_de_vm(struct VM* vm);         // con D.lock puesto

// registro (registro.c)
void kregistro_liberar(KRegistro* r);
const char* kregistro_ultima(const KRegistro* r);   // la última línea o NULL
/** JSON con las últimas n líneas (con D.lock puesto). */
void kregistro_json(const KRegistro* r, size_t n, JsonBuf* b);
/** Líneas nuevas desde `desde` (con D.lock puesto); devuelve el total actual. */
uint64_t kregistro_nuevas(const KRegistro* r, uint64_t desde, JsonBuf* b);
void klog_instalar(void);       // registro de DataCore -> archivo, stderr y registros
void klog_quitar(void);

// series de los tokens (series.c)
void kseries_cargar(void);
void kseries_liberar(void);
int64_t kseries_vista(const char* nombre);     // -1: ninguna
void kseries_anotar(const char* nombre, int64_t serie);

// scripts (scripts.c)
void kscripts_cargar_todos(void);
void kscripts_evento(const char* archivo, bool borrado);
void kscripts_revisar(void);
void kscripts_detener_todos(void);
void kscripts_liberar_zombis(bool todos);
/**
 * recargar: vuelve a comprobar el token y arranca. NULL si bien; si no, el
 * código del error y su mensaje en err: not_found, y al recargar también
 * invalid_token y not_startable (una app no corre en el demonio).
 */
const char* kscript_recargar(const char* nombre, char* err, size_t err_size);
const char* kscript_detener(const char* nombre, char* err, size_t err_size);
// encargos.c: lo que un script pide hacer con otro. Dejarlo, desde cualquier
// hilo (false: hay demasiados); atenderlos, solo el principal. entregadas: las
// de `quien` al pedirlo; si se lo pide a sí mismo, antes termina esa llamada.
bool kencargo_dejar(const char* quien, const char* persona, unsigned long long entregadas, bool parar, const char* nombre);
void kencargos_atender(void);
void kscripts_estado_json(JsonBuf* b);         // toma D.lock
void kscripts_permisos_json(JsonBuf* b);       // toma D.lock

// módulos (modulos.c)
void kmodulo_iniciar(KModulo* m);              // al crear el script
void kmodulo_destruir(KModulo* m);             // al quitarlo
/** El script terminó su código: aplica sus datos guardados y empieza a servir. */
void kmodulo_servir(KScript* s);
/** Deja de servir (espera al hilo) y responde not_running a lo que quede. */
void kmodulo_parar(KScript* s);
/** Borra los datos guardados del módulo (al quitarlo). */
void kmodulo_borrar_datos(const char* nombre);
/** Avisa en el registro de que los datos de un módulo que se quita siguen ahí. */
void kmodulo_avisar_datos(const char* nombre);
/**
 * Pone una petición en la cola del módulo. Con D.lock puesto. Si no se puede
 * (no existe, no es módulo, no sirve, cola llena), la deja hecha con el
 * error y devuelve false.
 */
bool kmodulo_encolar(KLlamada* ll);
/**
 * Petición KLL_MEM_* para el script ll->modulo (hilo principal). true si ya
 * tiene el resultado; false si fue a la cola de un módulo (se entrega como
 * sus llamadas).
 */
bool kmodulos_pedir_memoria(KLlamada* ll);
KLlamada* kllamada_nueva(KLlamadaTipo tipo, const char* modulo, const char* nombre, const char* args_json);
void kllamada_soltar(KLlamada* ll);
/** Llamadas hechas para conexiones (las toma el hilo principal). */
KLlamada* kmodulos_hechas_tomar(void);

/** La respuesta de `modules`; incluir (o NULL: todos) dice cuáles salen. Toma D.lock. */
void kmodulos_json(JsonBuf* b, bool (*incluir)(const char* modulo, void* ud), void* ud);
/** ,"exports":[...],"calls":N */
void kmodulo_exports_json(JsonBuf* b, const KModulo* m);

// memoria (memoria.c): root y variables globales de los scripts
#define KMEMORIA_VALOR_MAX (512u * 1024)   // la respuesta cabe en una línea (KLINEA_MAX)
#define KMEMORIA_ESPERA_MS 2000   // para tomar la VM entre dos cuantos
/** "null", "boolean", "number", "string", "array", "object", "function"... */
const char* kmemoria_tipo(KValue v);
/** Atiende una petición KLL_MEM_* con la VM ya tomada (este hilo la ejecuta). */
void kmemoria_atender(struct VM* vm, KLlamada* ll);
/** {"root":[{name,type}],"scripts":[{name,state,running}]} */
void kmemoria_resumen_json(JsonBuf* b);

#endif
