// El proceso que hace como root lo que pide un administrador desde otro equipo: `kintsugi-installer serve`
// (instalador_remoto.c), que lo comprueba todo otra vez. Se lanza antes de bajar de usuario, y solo si está
// encendido en access.json. Un encargo cada vez; el bucle del demonio no espera: su respuesta llega por poll.
#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/cuentas.h"
#include "logging.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define AYUDANTE KINTSUGI_PREFIJO "/lib/kintsugi/kintsugi-installer"

static struct {
    int      fd;
    pid_t    pid;
    bool     ocupado;
    uint64_t conexion;
    char     orden[32], objetivo[KALCANCE_MAX];
} Y = { .fd = -1 };

int kayudante_lanzar(const char* orden, const char* argumento, pid_t* pid) {
    const KRutas* r = &D.op.rutas;
    // Sin root no podría hacer nada (salvo en las pruebas, donde todo es de quien las corre).
    if (geteuid() != 0 && !r->prueba) return -1;
    const char* programa = r->prueba ? getenv("KINTSUGI_INSTALLER") : NULL;
    if (!programa || !*programa) programa = AYUDANTE;
    int par[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, par) != 0) return -1;
    *pid = fork();
    if (*pid == 0) {
        if (par[1] == 3 ? fcntl(3, F_SETFD, 0) != 0 : dup2(par[1], 3) != 3) _exit(127);
        close_range(4, ~0u, 0);
        char* sin_entorno[] = { NULL };
        const char* args[6] = { programa };
        size_t n = 1;
        if (r->prueba) args[n++] = "--data", args[n++] = r->datos;
        args[n++] = orden;
        args[n] = argumento;
        execve(programa, (char* const*)args, r->prueba ? environ : sin_entorno);
        _exit(127);
    }
    close(par[1]);
    if (*pid < 0) {
        close(par[0]);
        return -1;
    }
    fcntl(par[0], F_SETFL, O_NONBLOCK);
    return par[0];
}

void kayudante_iniciar(void) {
    KAcceso a;
    bool encendido = kacceso_abrir(D.op.rutas.acceso, &a, NULL, 0) && a.admin_remoto;
    kacceso_liberar(&a);
    if (encendido) Y.fd = kayudante_lanzar("serve", NULL, &Y.pid);
}

int kayudante_fd(void) { return Y.fd; }

void kayudante_cerrar(void) {
    if (Y.fd < 0) return;
    close(Y.fd);
    Y.fd = -1;
    while (waitpid(Y.pid, NULL, 0) < 0 && errno == EINTR) {}
}

static KConexionD* quien_espera(void) {
    for (size_t i = 0; i < D.n_conexiones; i++)
        if (D.conexiones[i]->id == Y.conexion) return D.conexiones[i];
    return NULL;
}

// La llave de un equipo que se acaba de añadir no se le da a quien lo pidió, sino un código que la entrega una vez
// (emparejar.c): así solo la tiene ese equipo.
#define CODIGO_S 600
static void dar_codigo(KConexionD* c, const char* llave) {
    char k[KCODIGO_LARGO + 1];
    kemparejar_revisar(false);
    bool ok = kemparejar_codigo(k) && kemparejar_abrir(k, llave, Y.objetivo, CODIGO_S, NULL);
    if (ok) {
        JsonBuf b;
        krespuesta_abrir(&b);
        json_buf_printf(&b, ",\"code\":\"%.4s-%.4s-%.4s-%.4s\",\"seconds\":%d", k, k + 4, k + 8, k + 12, CODIGO_S);
        krespuesta_enviar(c, &b);
    } else {
        kresponder_error(c, "limit", "it was added, but too many codes are open: ask for a new key for it later");
    }
    explicit_bzero(k, sizeof k);
}

void kayudante_leer(void) {
    char texto[4101];
    ssize_t n = recv(Y.fd, texto, sizeof texto - 1, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    bool vive = n > 0, bien = vive && texto[0] == '0';
    texto[vive ? n : 0] = '\0';
    if (!vive) {
        LOG_ERROR("The helper for changes from other computers ended");
        close(Y.fd);
        Y.fd = -1;
        waitpid(Y.pid, NULL, WNOHANG);
    }
    if (!Y.ocupado) return;
    Y.ocupado = false;
    // La primera línea, sin el símbolo de los errores.
    char* motivo = vive ? texto + 1 : "it could not be done";
    motivo[strcspn(motivo, "\n")] = '\0';
    if (strncmp(motivo, "❌ ", strlen("❌ ")) == 0) motivo += strlen("❌ ");
    KConexionD* c = quien_espera();
    bool llave = bien && !strcmp(Y.orden, "remote-add");
    if (!c) {
        explicit_bzero(texto, sizeof texto);
        return;
    }
    c->esperando_ayudante = false;
    // Lo que cambia access.json ya lo apunta accesos.c.
    if (!bien || !strcmp(Y.orden, "permissions") || !strcmp(Y.orden, "remove") || !strcmp(Y.orden, "gateway-renew"))
        kconexion_auditar(c, Y.orden, Y.objetivo, bien, bien ? "" : motivo);
    if (llave) dar_codigo(c, motivo);
    else if (bien) kresponder_ok(c, NULL);
    else kresponder_error(c, "failed", "%s", motivo);
    explicit_bzero(texto, sizeof texto);
    kprotocolo_atender(c);
}

// `encargo`: ["ORDEN","ARGUMENTO"...] en JSON.
static void pedir(KConexionD* c, const char* encargo) {
    KValue lista = KV_NULL;
    char err[96];
    bool ok = encargo && json_parse(encargo, strlen(encargo), &lista, err, sizeof err) && dc_is_array(lista) &&
              dc_array_len(lista) >= 2;
    JsonBuf b;   // de bytes: partes acabadas en \0
    json_buf_init(&b);
    json_buf_put(&b, c->remoto_token, strlen(c->remoto_token) + 1);
    for (uint32_t i = 0; ok && i < dc_array_len(lista); i++) {
        KValue v = dc_array_get(lista, i);
        ok = dc_is_string(v);
        if (ok) json_buf_put(&b, dc_string_chars(v), strlen(dc_string_chars(v)) + 1);
    }
    if (!ok || !b.data) {
        kresponder_error(c, "usage", "usage: admin change [\"ORDER\",\"ARGUMENT\",...]");
    } else if (Y.fd < 0) {
        kresponder_error(c, "admin_off", "that computer does not accept changes from others. There, run: "
                                         "kintsugictl access admin on");
    } else if (Y.ocupado) {
        kresponder_error(c, "busy", "another change is being made: try again");
    } else if (send(Y.fd, b.data, b.len, MSG_NOSIGNAL) != (ssize_t)b.len) {
        kresponder_error(c, "error", "it could not be done");
    } else {
        const char* orden = dc_string_chars(dc_array_get(lista, 0));
        uint32_t cual = strncmp(orden, "access-", 7) == 0 ? 2 : 1;   // delante va la serie
        snprintf(Y.orden, sizeof Y.orden, "%s", orden);
        snprintf(Y.objetivo, sizeof Y.objetivo, "%s",
                 cual < dc_array_len(lista) ? dc_string_chars(dc_array_get(lista, cual)) : "");
        // Mal escrita, lo que hay ahí puede ser la contraseña: no se apunta.
        if (!strncmp(orden, "access-user-", 12) && !kcuenta_nombre_vale(Y.objetivo)) Y.objetivo[0] = '\0';
        Y.ocupado = c->esperando_ayudante = true;
        Y.conexion = c->id;
    }
    if (b.data) explicit_bzero(b.data, b.len);
    json_buf_free(&b);
    dc_release(lista);
}

// admin access | users | people | audit [N] | change [...]: lo de una conexión remota con el permiso admin.
void korden_admin(KConexionD* c, const KPeticion* p) {
    const char* que = p->argc > 1 ? p->argv[1] : "";
    if (!c->remota) {
        kresponder_error(c, "usage", "only for connections from other computers: here, use kintsugictl access");
    } else if (!strcmp(que, "access")) {
        JsonBuf b;
        krespuesta_abrir(&b);
        json_buf_puts(&b, ",\"access\":");
        kaccesos_json(&b, Y.fd >= 0);
        krespuesta_enviar(c, &b);
    } else if (!strcmp(que, "users")) {
        JsonBuf b;
        krespuesta_abrir(&b);
        json_buf_puts(&b, ",\"users\":");
        kaccesos_cuentas_json(&b);
        krespuesta_enviar(c, &b);
    } else if (!strcmp(que, "people")) {
        korden_people(c, p);
    } else if (!strcmp(que, "audit")) {
        long n = p->argc > 2 ? strtol(p->argv[2], NULL, 10) : 50;
        JsonBuf b;
        krespuesta_abrir(&b);
        json_buf_puts(&b, ",\"entries\":");
        kauditoria_json(n < 1 || n > 200 ? 200 : (size_t)n, &b);
        krespuesta_enviar(c, &b);
    } else if (!strcmp(que, "change")) {
        pedir(c, kpeticion_resto(p, 2));
    } else {
        kresponder_error(c, "usage", "usage: admin access | users | people | audit [N] | change [...]");
    }
}
