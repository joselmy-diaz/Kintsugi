// Los servicios de systemd, que los dice a cualquiera por D-Bus (demonio/sistema.h).
#include "demonio/sistema.h"
#include <stdio.h>
#include <string.h>

#define ERR(...) do { if (err && err_size) snprintf(err, err_size, __VA_ARGS__); } while (0)

#ifdef KINTSUGI_CON_DBUS
#include <dbus/dbus.h>

#define ESPERA_MS 1000   // lo puede pedir el hilo principal

static const char* estado(const char* activo) {
    static const char* const NOMBRES[][2] = {
        { "active", "running" }, { "reloading", "running" }, { "inactive", "stopped" },
        { "failed", "failed" }, { "activating", "starting" }, { "deactivating", "stopping" },
    };
    for (size_t i = 0; i < sizeof NOMBRES / sizeof *NOMBRES; i++)
        if (strcmp(activo, NOMBRES[i][0]) == 0) return NOMBRES[i][1];
    return "unknown";
}

// Un a(ssssssouso): nombre, descripción, cargado, activo... Los que no son servicios o no existen no salen.
static void poner(JsonBuf* b, DBusMessageIter* lista, bool* faltan) {
    int n = 0;
    for (; dbus_message_iter_get_arg_type(lista) == DBUS_TYPE_STRUCT; dbus_message_iter_next(lista)) {
        DBusMessageIter u;
        const char* t[4] = { "", "", "", "" };
        dbus_message_iter_recurse(lista, &u);
        for (int i = 0; i < 4 && dbus_message_iter_get_arg_type(&u) == DBUS_TYPE_STRING; i++, dbus_message_iter_next(&u))
            dbus_message_iter_get_basic(&u, &t[i]);
        size_t largo = strlen(t[0]);
        if (largo <= 8 || strcmp(t[0] + largo - 8, ".service") != 0 || strcmp(t[2], "loaded") != 0) continue;
        if (n == KSISTEMA_SERVICIOS || b->len > 48000) {
            *faltan = true;
            return;
        }
        char nombre[128];
        snprintf(nombre, sizeof nombre, "%.*s", (int)(largo - 8 < 127 ? largo - 8 : 127), t[0]);
        json_buf_puts(b, n++ ? ",{\"name\":" : "{\"name\":");
        ksistema_texto(b, nombre);
        json_buf_puts(b, ",\"description\":");
        char descripcion[96];
        snprintf(descripcion, sizeof descripcion, "%.95s", t[1]);
        ksistema_texto(b, descripcion);
        json_buf_printf(b, ",\"state\":\"%s\",\"enabled\":null}", estado(t[3]));
    }
}

bool ksistema_systemd(JsonBuf* b, bool* faltan, char* err, size_t err_size) {
    DBusError e;
    dbus_error_init(&e);
    DBusConnection* bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, &e);
    DBusMessage *pide = NULL, *da = NULL;
    DBusMessageIter i, lista;
    bool ok = false;
    if (bus) {
        dbus_connection_set_exit_on_disconnect(bus, FALSE);
        pide = dbus_message_new_method_call("org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                                            "org.freedesktop.systemd1.Manager", "ListUnits");
        da = pide ? dbus_connection_send_with_reply_and_block(bus, pide, ESPERA_MS, &e) : NULL;
        ok = da && dbus_message_has_signature(da, "a(ssssssouso)") && dbus_message_iter_init(da, &i);
    }
    if (ok) {
        dbus_message_iter_recurse(&i, &lista);
        poner(b, &lista, faltan);
    } else ERR("systemd did not answer: %s", dbus_error_is_set(&e) ? e.message : "unexpected answer");
    if (da) dbus_message_unref(da);
    if (pide) dbus_message_unref(pide);
    if (bus) {
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
    }
    dbus_error_free(&e);
    return ok;
}
#else
bool ksistema_systemd(JsonBuf* b, bool* faltan, char* err, size_t err_size) {
    (void)b; (void)faltan;
    ERR("this Kintsugi was built without D-Bus");
    return false;
}
#endif
