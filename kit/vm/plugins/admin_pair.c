// Plugin admin: conectarse al demonio de otra máquina con un código (ctl/connect.pz).
//
//   admin.pair(url, {prompt})     lee el código y empareja: {ok, error, name, token, certificate, expires}
//   admin.nearby(seconds)         los de esta red que se pueden emparejar ahora: {ok, error, computers}
//   admin.pair_request(url, name)   que ese equipo enseñe un código en su pantalla: {ok, error, seconds}
//   admin.remote_saved(name)      {ok, error, exists, url}: qué hay guardado con ese nombre
//   admin.remote_save(name, {url, token, certificate, expires})   {ok, error, ca}
//   admin.remote_renew(name)      renueva el certificado de ese equipo desde este: {ok, error, expires}
//   admin.remote_terminal(name)   una terminal de ese equipo en esta, hasta que acabe: {ok, error, exit}
//
// El código se lee aquí y no con console.input: así no pasa por la VM y se puede borrar.
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "logging.h"
#include "utils/json.h"
#include "buscar.h"
#include "emparejar.h"
#include "guardados.h"
#include "remoto.h"

#define TEXTO_MAX 128   // el código con guiones y espacios de sobra

static KValue mal(const char* error) {
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_FALSE);
    kfn_put(r, "error", dc_string_new(error));
    return r;
}

// Una línea de la entrada, byte a byte: stdio se quedaría con una copia. false si se
// canceló o no hay nada. En una terminal no se ve lo que se escribe, y Ctrl+C se
// atiende aquí para no dejarla sin eco.
static bool leer_codigo(const char* prompt, char texto[TEXTO_MAX]) {
    struct termios antes, ahora;
    bool terminal = tcgetattr(STDIN_FILENO, &antes) == 0;
    if (terminal) {
        ahora = antes;
        ahora.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG);
        ahora.c_cc[VMIN] = 1;
        ahora.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &ahora);
    }
    if (prompt && *prompt) {
        fputs(prompt, stderr);
        fflush(stderr);
    }
    size_t n = 0;
    bool ok = false;
    for (;;) {
        char c;
        ssize_t k = read(STDIN_FILENO, &c, 1);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0 || (terminal && c == 4)) {   // fin de la entrada, o Ctrl+D
            ok = n > 0;
            break;
        }
        if (c == '\n' || c == '\r') {
            ok = true;
            break;
        }
        if (terminal && (c == 3 || c == 28)) break;   // Ctrl+C, Ctrl+\.
        if (terminal && (c == 127 || c == 8)) {
            if (n > 0) n--;
        } else if (terminal && c == 21) {   // Ctrl+U
            n = 0;
        } else if (n < TEXTO_MAX - 1) {
            texto[n++] = c;
        }
    }
    texto[n] = '\0';
    if (terminal) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &antes);
        fputc('\n', stderr);
    }
    return ok;
}

KFN_ARGS(admin_pair) {
    Args* a = argsNew(2);
    argAdd(a, "url", ARG_STR, KV_NULL);
    argAdd(a, "options", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(admin_pair) {
    return "Reads a code from the input (hidden in a terminal) and pairs with the kintsugi-gateway at url (wss://): "
           "{ok, error, name, computer, token, certificate, expires}. Options: prompt";
}
KFN_FUN(admin_pair) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.pair")) return KV_NULL;
    const char* url = kfn_text(args, 0);
    KValue opciones = kfn_arg(args, 1);
    KValue prompt = dc_is_dict(opciones) ? dc_dict_get(opciones, "prompt") : KV_NULL;
    if (!url || !*url) return mal("give the URL");
    char texto[TEXTO_MAX], codigo[KCODIGO_LARGO + 1];
    bool leido = leer_codigo(dc_is_string(prompt) ? dc_string_chars(prompt) : NULL, texto);
    bool vale = leido && kremoto_codigo(texto, codigo);
    explicit_bzero(texto, sizeof texto);
    if (!leido) return mal("no code");
    if (!vale) return mal("that is not a code: it has 16 letters and digits, like K7QF-2M9X-4TRC-8WPD");
    char err[512];
    KEmparejado e;
    bool ok = kremoto_emparejar(url, codigo, 15000, &e, err, sizeof err);
    explicit_bzero(codigo, sizeof codigo);
    if (!ok) return mal(err);
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_TRUE);
    kfn_put(r, "name", dc_string_new(e.nombre));
    kfn_put(r, "computer", dc_string_new(e.equipo));
    kfn_put(r, "token", dc_string_new(e.token));
    kfn_put(r, "certificate", dc_string_new(e.certificado));
    dc_dict_put(r, "expires", kv_int(e.caduca));
    kremoto_emparejado_soltar(&e);
    return r;
}

KFN_ARGS(admin_nearby) {
    Args* a = argsNew(1);
    argAdd(a, "seconds", ARG_NUM, KV_NULL);
    return a;
}
KFN_DESC(admin_nearby) {
    return "Searches this network for computers that can be paired now, for those seconds (2; 10 at most): {ok, error, "
           "computers: [{name, id, addresses, port, requests}]}. Anyone can answer: the code proves who it is";
}
KFN_FUN(admin_nearby) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.nearby")) return KV_NULL;
    KValue s = kfn_arg(args, 0);
    double segundos = kv_is_number(s) ? kv_to_number(s) : 2;
    if (!(segundos >= 0.1 && segundos <= 10)) return mal("give between 0.1 and 10 seconds");
    KCercano* todos = calloc(KBUSCAR_MAX, sizeof *todos);
    if (!todos) return mal("out of memory");
    char err[256];
    int n = kbuscar_cercanos(todos, (int)(segundos * 1000), err, sizeof err);
    if (n < 0) {
        free(todos);
        return mal(err);
    }
    KValue lista = dc_array_new((uint32_t)n);
    for (int i = 0; i < n; i++) {
        const KCercano* c = &todos[i];
        KValue uno = dc_tree_new(), direcciones = dc_array_new((uint32_t)c->n);
        for (size_t k = 0; k < c->n; k++) {
            KValue d = dc_string_new(c->direcciones[k]);
            dc_array_push(direcciones, d);
            dc_release(d);
        }
        kfn_put(uno, "name", dc_string_new(c->nombre));
        kfn_put(uno, "id", dc_string_new(c->id));
        kfn_put(uno, "addresses", direcciones);
        dc_dict_put(uno, "port", kv_int(c->puerto));
        dc_dict_put(uno, "requests", kv_bool(c->pide));
        dc_array_push(lista, uno);
        dc_release(uno);
    }
    free(todos);
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_TRUE);
    kfn_put(r, "computers", lista);
    return r;
}

KFN_ARGS(admin_pair_request) {
    Args* a = argsNew(2);
    argAdd(a, "url", ARG_STR, KV_NULL);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_pair_request) {
    return "Asks the computer of the kintsugi-gateway at url (wss://) to show a code on its screen; name: who asks, as it "
           "will be seen there. {ok, error, seconds}: the code is not in the answer";
}
KFN_FUN(admin_pair_request) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.pair_request")) return KV_NULL;
    const char *url = kfn_text(args, 0), *nombre = kfn_text(args, 1);
    if (!url || !*url) return mal("give the URL");
    if (!kremoto_nombre_valido(nombre)) return mal("invalid name (letters, digits, '.', '_' and '-', up to 64)");
    char err[512];
    int segundos = 0;
    if (!kremoto_pedir_codigo(url, nombre, 20000, &segundos, err, sizeof err)) return mal(err);
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_TRUE);
    dc_dict_put(r, "seconds", kv_int(segundos));
    return r;
}

KFN_ARGS(admin_remote_saved) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_remote_saved) {
    return "Looks for a saved connection: {ok: false, error} if the name is not valid, or {ok, exists, url} "
           "(url: null if it cannot be read)";
}
KFN_FUN(admin_remote_saved) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.remote_saved")) return KV_NULL;
    const char* nombre = kfn_text(args, 0);
    if (!kremoto_nombre_valido(nombre)) return mal("invalid name (letters, digits, '.', '_' and '-', up to 64)");
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_TRUE);
    dc_dict_put(r, "exists", kv_bool(kremoto_guardado_existe(nombre)));
    KRemotoGuardado g;
    char err[512];
    if (kremoto_guardado_leer(nombre, &g, err, sizeof err)) {
        kfn_put(r, "url", dc_string_new(g.url));
        kremoto_guardado_soltar(&g);
    }
    return r;
}

KFN_ARGS(admin_remote_save) {
    Args* a = argsNew(2);
    argAdd(a, "name", ARG_STR, KV_NULL);
    argAdd(a, "data", ARG_ANY, KV_NULL);
    return a;
}
KFN_DESC(admin_remote_save) {
    return "Saves a connection for KINTSUGI_REMOTE=NAME, or replaces it; data: {url, token, certificate, expires}. "
           "{ok, error, ca (the path of its certificate)}";
}
KFN_FUN(admin_remote_save) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.remote_save")) return KV_NULL;
    const char* nombre = kfn_text(args, 0);
    KValue d = kfn_arg(args, 1);
    const char* url = dc_is_dict(d) ? json_get_string(d, "url") : NULL;
    const char* token = dc_is_dict(d) ? json_get_string(d, "token") : NULL;
    const char* certificado = dc_is_dict(d) ? json_get_string(d, "certificate") : NULL;
    int64_t caduca = 0;
    if (!nombre || !url || !token || !certificado) {
        LOG_ERROR("admin.remote_save: give a name and {url, token, certificate, expires}");
        return KV_NULL;
    }
    json_get_int(d, "expires", &caduca);
    char ca[PATH_MAX], err[512];
    if (!kremoto_guardar(nombre, url, token, certificado, caduca, ca, err, sizeof err)) return mal(err);
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_TRUE);
    kfn_put(r, "ca", dc_string_new(ca));
    return r;
}

KFN_ARGS(admin_remote_renew) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_remote_renew) {
    return "Asks the computer of a saved connection to renew the certificate of its gateway, with the same key: "
           "{ok, error, expires}. It needs the permission admin there";
}
KFN_FUN(admin_remote_renew) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.remote_renew")) return KV_NULL;
    char err[512];
    long long caduca = 0;
    KRemotoGuardado g = { 0 };
    if (!kremoto_guardado_leer(kfn_text(args, 0), &g, err, sizeof err)) return mal(err);
    bool ok = kremoto_renovar(g.url, g.token, g.ca, &caduca, err, sizeof err);
    kremoto_guardado_soltar(&g);
    if (!ok) return mal(err);
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_TRUE);
    dc_dict_put(r, "expires", kv_int(caduca));
    return r;
}

KFN_ARGS(admin_remote_terminal) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC(admin_remote_terminal) {
    return "A terminal of the computer of a saved connection, in the one of this program, until its shell ends: "
           "{ok, error, exit}. It needs the permission terminal.open there";
}
KFN_FUN(admin_remote_terminal) {
    (void)self;
    if (!kfn_outside_daemon(ctx, "admin.remote_terminal")) return KV_NULL;
    char err[512] = "";
    int codigo = -1;
    KRemotoGuardado g = { 0 };
    if (!kremoto_guardado_leer(kfn_text(args, 0), &g, err, sizeof err)) return mal(err);
    KRemoto* c = kremoto_conectar(g.url, g.token, g.ca, 0, NULL, err, sizeof err);
    kremoto_guardado_soltar(&g);
    bool ok = c && kremoto_terminal(c, &codigo, err, sizeof err);
    kremoto_cerrar(c);
    if (!ok) return mal(err);
    KValue r = dc_tree_new();
    dc_dict_put(r, "ok", KV_TRUE);
    dc_dict_put(r, "exit", kv_int(codigo));
    return r;
}
