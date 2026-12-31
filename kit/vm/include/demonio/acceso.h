#ifndef KINTSUGI_DEMONIO_ACCESO_H
#define KINTSUGI_DEMONIO_ACCESO_H

/**
 * Qué puede cada equipo que llega por la pasarela: access.json, de root
 * (docs/implementation/administrador.md). El token remoto dice quién es; esto,
 * qué puede. Quien no está en el archivo tiene los permisos firmados de su token.
 *
 *   {"version":1,"serial":7,
 *    "groups":{"support":[{"permission":"scripts.view","scope":""}]},
 *    "people":{"laptop":{"enabled":true,"groups":["support"],"permissions":[]}},
 *    "changes":[{"serial":7,"time":"2026-12-27T10:00:00","by":"ana","action":"access.disable","target":"laptop"}]}
 *
 * Cada uno puede lo de su lista y lo de sus grupos. Los grupos los hace quien
 * administra: no hay ninguno de fábrica.
 *
 * `shares` (si falta, ninguna): las carpetas compartidas, [{"folder","write","hidden"}]. Los
 * permisos shares.* solo llegan a ellas, también con "*".
 *
 * `remote_admin` (si falta, no): quien tiene `admin` puede cambiar cosas desde otro equipo
 * (instalador_remoto.c). Solo se enciende en el propio equipo.
 *
 * `remote_users` (si falta, no): además, ese administrador puede añadir equipos y cuentas de Linux desde el suyo.
 * Solo se enciende en el propio equipo, y no vale sin `remote_admin`.
 *
 * `users_off` (si falta, ninguna): las cuentas de Linux que se apagaron desde Kintsugi (cuentas.h).
 *
 * `terminal` (si falta, no): la cuenta de Linux con que quien tiene terminal.open abre una terminal desde otro
 * equipo (instalador_terminales.c). Solo se enciende en el propio equipo.
 *
 * `name` (si falta, el de host): cómo se llama este equipo para los demás.
 *
 * `changes`: los últimos cambios, que el demonio copia a su registro (auditoria.c).
 */

#include "demonio/token.h"

#define KACCESO_VERSION 1
#define KACCESO_TEXTO_MAX (4u * 1024 * 1024)
#define KACCESO_PERSONAS_MAX 256
#define KACCESO_GRUPOS_MAX 64
#define KACCESO_GRUPOS_DE_UNO 16
#define KACCESO_CAMBIOS_MAX 32
#define KACCESO_CARPETAS_MAX 64
#define KACCESO_EQUIPO_MAX 64             // el nombre de un equipo y su final: cabe en mDNS
#define KACCESO_CUENTA_MAX 33             // un usuario de Linux y su final
#define KACCESO_APAGADAS_MAX 256

typedef struct {
    KPermiso* lista;
    size_t    n;
} KPermisos;

typedef struct {
    char      nombre[KNOMBRE_MAX + 1];
    KPermisos permisos;
} KGrupo;

typedef struct {
    char      nombre[KNOMBRE_MAX + 1];
    bool      activa;
    KPermisos permisos;                      // los suyos
    char      grupos[KACCESO_GRUPOS_DE_UNO][KNOMBRE_MAX + 1];
    size_t    n_grupos;
} KPersona;

typedef struct {
    int64_t serie;
    char    hora[32];
    char    por[64];
    char    accion[32];
    char    objetivo[KALCANCE_MAX];
} KCambio;

typedef struct {
    char carpeta[KALCANCE_MAX];
    bool escribir;
    bool ocultos;                            // también lo que empieza por punto
} KCompartida;

typedef struct {
    int64_t   serie;                         // la del último cambio
    bool      admin_remoto;
    bool      usuarios_remotos;
    bool      pantalla;                      // `screen`: los módulos pueden poner apps en la pantalla
    char      terminal[KACCESO_CUENTA_MAX];  // la cuenta de las terminales de otros equipos; "": no se abren
    char      equipo[KACCESO_EQUIPO_MAX];    // el nombre de este equipo; "": el de host
    KGrupo*   grupos;    size_t n_grupos;
    KPersona* personas;  size_t n_personas;
    KCompartida* carpetas; size_t n_carpetas;
    char    (*apagadas)[KACCESO_CUENTA_MAX]; size_t n_apagadas;
    KCambio   cambios[KACCESO_CAMBIOS_MAX];  size_t n_cambios;   // del más viejo al más nuevo
} KAcceso;

/** Lee el texto. Todo tiene que valer: si no, false y nada. */
bool   kacceso_leer(const char* json, size_t len, KAcceso* out, char* err, size_t err_size);
/** Lee el archivo; si no existe, vacío y true. */
bool   kacceso_abrir(const char* ruta, KAcceso* out, char* err, size_t err_size);
char*  kacceso_json(const KAcceso* a);
/** Cómo se llama este equipo: el que se eligió o, si no, el de host (en minúsculas, sin el dominio). `a` puede ser NULL. */
void   kacceso_equipo(const KAcceso* a, char out[KACCESO_EQUIPO_MAX]);
bool   kacceso_equipo_vale(const char* nombre);
void   kacceso_liberar(KAcceso* a);
const KPersona* kacceso_persona(const KAcceso* a, const char* nombre);
/** La compartida más honda que contiene `ruta`, o NULL. */
const KCompartida* kacceso_carpeta(const KAcceso* a, const char* ruta);
const KGrupo*   kacceso_grupo(const KAcceso* a, const char* nombre);
/** Todo lo que puede: lo suyo y lo de sus grupos, sin repetir. false si no cabe. */
bool   kacceso_permisos(const KAcceso* a, const KPersona* p, KPermiso out[KPERMISOS_MAX], size_t* n);

// Cambios (solo kintsugi-installer). false con el motivo; en ese caso `a` ya no se guarda.
/** Crea la persona (encendida y sin grupos) o le cambia su lista. */
bool   kacceso_poner(KAcceso* a, const char* nombre, const KPermiso* p, size_t n, char* err, size_t err_size);
bool   kacceso_encender(KAcceso* a, const char* nombre, bool activa, char* err, size_t err_size);
bool   kacceso_poner_grupos(KAcceso* a, const char* nombre, const char* const* grupos, size_t n,
                            char* err, size_t err_size);
/** true si estaba. */
bool   kacceso_quitar(KAcceso* a, const char* nombre);
/** Crea el grupo o le cambia su lista. */
bool   kacceso_poner_grupo(KAcceso* a, const char* nombre, const KPermiso* p, size_t n, char* err, size_t err_size);
/** Lo quita también de quien lo tiene. */
bool   kacceso_quitar_grupo(KAcceso* a, const char* nombre, char* err, size_t err_size);
/** Comparte una carpeta o cambia cómo. Sin mirar si existe ni si conviene: eso es del instalador. */
bool   kacceso_compartir(KAcceso* a, const char* carpeta, bool escribir, bool ocultos, char* err, size_t err_size);
/** true si estaba. */
bool   kacceso_no_compartir(KAcceso* a, const char* carpeta);
bool   kacceso_cuenta_apagada(const KAcceso* a, const char* cuenta);
/** Apunta que una cuenta de Linux está apagada, o que ya no. */
bool   kacceso_apagar_cuenta(KAcceso* a, const char* cuenta, bool apagada, char* err, size_t err_size);
void   kacceso_anotar(KAcceso* a, const char* hora, const char* por, const char* accion, const char* objetivo);

#endif
