#include "demonio/rutas.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SET(campo, ...) snprintf(r->campo, sizeof r->campo, __VA_ARGS__)

void krutas_sistema(KRutas* r) {
    memset(r, 0, sizeof *r);
    SET(datos, "%s", KINTSUGI_DIR_DATOS);
    SET(scripts, "%s/scripts", KINTSUGI_DIR_DATOS);
    SET(remoto, "%s/remote", KINTSUGI_DIR_DATOS);
    SET(acceso, "%s/access.json", KINTSUGI_DIR_DATOS);
    SET(estado, "%s/state", KINTSUGI_DIR_DATOS);
    SET(serie, "%s/serial", KINTSUGI_DIR_DATOS);
    SET(run, "%s", KINTSUGI_DIR_RUN);
    SET(socket, "%s/kintsugi.sock", KINTSUGI_DIR_RUN);
    SET(log_dir, "%s", KINTSUGI_DIR_LOG);
    SET(registro, "%s/daemon.log", KINTSUGI_DIR_LOG);
    SET(clave_privada, "%s/signing.key", KINTSUGI_DIR_CONF);
    SET(clave_publica, "%s/signing.pub", KINTSUGI_DIR_CONF);
    SET(pasarela_conf, "%s/gateway.conf", KINTSUGI_DIR_CONF);
    SET(dispositivos_conf, "%s/devices.conf", KINTSUGI_DIR_CONF);
    SET(pasarela_dir, "%s/gateway", KINTSUGI_DIR_CONF);
    r->prueba = false;
}

bool krutas_datos(KRutas* r, const char* dir) {
    memset(r, 0, sizeof *r);
    // El socket de un AF_UNIX no admite rutas largas (108 bytes).
    if (strlen(dir) > 80) return false;
    SET(datos, "%s", dir);
    SET(scripts, "%s/scripts", dir);
    SET(remoto, "%s/remote", dir);
    SET(acceso, "%s/access.json", dir);
    SET(estado, "%s/state", dir);
    SET(serie, "%s/serial", dir);
    SET(run, "%s", dir);
    SET(socket, "%s/kintsugi.sock", dir);
    SET(log_dir, "%s", dir);
    SET(registro, "%s/daemon.log", dir);
    SET(clave_privada, "%s/signing.key", dir);
    SET(clave_publica, "%s/signing.pub", dir);
    SET(pasarela_conf, "%s/gateway.conf", dir);
    SET(dispositivos_conf, "%s/devices.conf", dir);
    SET(pasarela_dir, "%s/gateway", dir);
    r->prueba = true;
    return true;
}

const char* krutas_socket_cliente(void) {
    const char* env = getenv("KINTSUGI_SOCKET");
    if (env && *env) return env;
    return KINTSUGI_DIR_RUN "/kintsugi.sock";
}
