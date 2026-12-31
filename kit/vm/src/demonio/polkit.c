#include "demonio/polkit.h"
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef KINTSUGI_CON_DBUS
#include <dbus/dbus.h>
#include <pthread.h>
#endif

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

// 0 = polkit, 1 = siempre sí, 2 = siempre no, 3 = sí solo a los permisos
// temporales (request) y no a lo demás: así se prueba que el alcance que se
// concede es el único que vale. 4 = sí solo la primera vez: un hijo de vm.run
// que tiene permisos es porque los heredó (inherit).
static atomic_int g_prueba = 0;
static atomic_bool g_prueba_usada = false;

void kpolkit_modo_prueba(const char* respuesta) {
    int modo = 0;
    if (respuesta && strcmp(respuesta, "yes") == 0) modo = 1;
    else if (respuesta && strcmp(respuesta, "requests") == 0) modo = 3;
    else if (respuesta && strcmp(respuesta, "once") == 0) modo = 4;
    else if (respuesta) modo = 2;
    atomic_store(&g_prueba, modo);
}

uint64_t kproceso_inicio(pid_t pid) {
    char ruta[64];
    snprintf(ruta, sizeof ruta, "/proc/%d/stat", (int)pid);
    FILE* f = fopen(ruta, "re");
    if (!f) return 0;
    char linea[1024];
    size_t n = fread(linea, 1, sizeof linea - 1, f);
    fclose(f);
    linea[n] = '\0';
    // El nombre (campo 2) va entre paréntesis y puede tener espacios.
    char* p = strrchr(linea, ')');
    if (!p) return 0;
    p++;
    // Tras ')' vienen los campos 3, 4, ...: el 22 es el inicio.
    unsigned long long valor = 0;
    for (int campo = 3; campo <= 22 && p; campo++) {
        while (*p == ' ') p++;
        if (campo == 22) {
            valor = strtoull(p, NULL, 10);
            break;
        }
        p = strchr(p, ' ');
    }
    return (uint64_t)valor;
}

pid_t kproceso_padre(pid_t pid) {
    char ruta[64];
    snprintf(ruta, sizeof ruta, "/proc/%d/stat", (int)pid);
    FILE* f = fopen(ruta, "re");
    if (!f) return 0;
    char linea[1024];
    size_t n = fread(linea, 1, sizeof linea - 1, f);
    fclose(f);
    linea[n] = '\0';
    // Tras el nombre entre paréntesis: estado (campo 3) y padre (campo 4).
    char* p = strrchr(linea, ')');
    if (!p) return 0;
    char estado;
    int padre = 0;
    if (sscanf(p + 1, " %c %d", &estado, &padre) != 2) return 0;
    return (pid_t)padre;
}

void kproceso_script(pid_t pid, char* out, size_t size) {
    if (size) out[0] = '\0';
    char ruta[64];
    snprintf(ruta, sizeof ruta, "/proc/%d/cmdline", (int)pid);
    int fd = open(ruta, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    // El primer argumento que acaba en .pz
    for (char* p = buf; p < buf + n; p += strlen(p) + 1) {
        size_t len = strlen(p);
        if (len > 3 && strcmp(p + len - 3, ".pz") == 0) {
            snprintf(out, size, "%s", p);
            return;
        }
    }
}

#ifdef KINTSUGI_CON_DBUS

static pthread_once_t g_dbus_once = PTHREAD_ONCE_INIT;
static void dbus_iniciar(void) { dbus_threads_init_default(); }

static void dict_uint32(DBusMessageIter* dict, const char* clave, uint32_t valor) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &clave);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "u", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &valor);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void dict_uint64(DBusMessageIter* dict, const char* clave, uint64_t valor) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &clave);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "t", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT64, &valor);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void dict_int32(DBusMessageIter* dict, const char* clave, int32_t valor) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &clave);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "i", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &valor);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static KAut polkit_real(pid_t pid, uint64_t inicio, uid_t uid, const char* accion,
                        const char* const* detalles, bool interactivo,
                        char* err, size_t err_size) {
    pthread_once(&g_dbus_once, dbus_iniciar);
    DBusError e;
    dbus_error_init(&e);
    DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &e);
    if (!conn) {
        ERR("could not connect to the system D-Bus: %s", e.message ? e.message : "");
        dbus_error_free(&e);
        return KAUT_ERROR;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);

    DBusMessage* msg = dbus_message_new_method_call(
        "org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority",
        "org.freedesktop.PolicyKit1.Authority", "CheckAuthorization");
    DBusMessageIter it, subject, dict, details;
    dbus_message_iter_init_append(msg, &it);

    // subject: (sa{sv})
    dbus_message_iter_open_container(&it, DBUS_TYPE_STRUCT, NULL, &subject);
    const char* tipo = "unix-process";
    dbus_message_iter_append_basic(&subject, DBUS_TYPE_STRING, &tipo);
    dbus_message_iter_open_container(&subject, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dict_uint32(&dict, "pid", (uint32_t)pid);
    dict_uint64(&dict, "start-time", inicio);
    dict_int32(&dict, "uid", (int32_t)uid);
    dbus_message_iter_close_container(&subject, &dict);
    dbus_message_iter_close_container(&it, &subject);

    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &accion);

    // details: a{ss}
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{ss}", &details);
    for (size_t i = 0; detalles && detalles[i] && detalles[i + 1]; i += 2) {
        DBusMessageIter entry;
        dbus_message_iter_open_container(&details, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &detalles[i]);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &detalles[i + 1]);
        dbus_message_iter_close_container(&details, &entry);
    }
    dbus_message_iter_close_container(&it, &details);

    uint32_t flags = interactivo ? 1u : 0u;   // AllowUserInteraction
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &flags);
    const char* cancelacion = "";
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &cancelacion);

    // Hasta 5 minutos: el usuario puede tardar en escribir la contraseña.
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(conn, msg, 300000, &e);
    dbus_message_unref(msg);
    KAut resultado = KAUT_ERROR;
    if (!reply) {
        ERR("polkit did not answer: %s", e.message ? e.message : "");
        dbus_error_free(&e);
    } else {
        DBusMessageIter r, st;
        dbus_bool_t autorizado = FALSE;
        if (dbus_message_iter_init(reply, &r) && dbus_message_iter_get_arg_type(&r) == DBUS_TYPE_STRUCT) {
            dbus_message_iter_recurse(&r, &st);
            if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_BOOLEAN) {
                dbus_message_iter_get_basic(&st, &autorizado);
                resultado = autorizado ? KAUT_SI : KAUT_NO;
            }
        }
        if (resultado == KAUT_ERROR) ERR("invalid answer from polkit");
        dbus_message_unref(reply);
    }
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return resultado;
}

#endif

KAut kpolkit_comprobar(pid_t pid, uint64_t inicio, uid_t uid, const char* accion,
                       const char* const* detalles, bool interactivo,
                       char* err, size_t err_size) {
    int prueba = atomic_load(&g_prueba);
    if (prueba == 4) prueba = atomic_exchange(&g_prueba_usada, true) ? 2 : 1;
    if (prueba == 3) {
        bool temporal = accion && (strcmp(accion, KACCION_TEMPORAL) == 0 || strcmp(accion, KACCION_TEMPORAL_ADMIN) == 0);
        prueba = temporal ? 1 : 2;
    }
    if (prueba == 1) return KAUT_SI;
    if (prueba == 2) {
        ERR("authorization denied (test mode)");
        return KAUT_NO;
    }
#ifdef KINTSUGI_CON_DBUS
    return polkit_real(pid, inicio, uid, accion, detalles, interactivo, err, err_size);
#else
    (void)pid; (void)inicio; (void)uid; (void)accion; (void)detalles; (void)interactivo;
    ERR("Kintsugi was built without D-Bus: cannot ask polkit");
    return KAUT_ERROR;
#endif
}
