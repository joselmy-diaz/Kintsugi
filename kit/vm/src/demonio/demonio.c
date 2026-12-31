#define _GNU_SOURCE
#include "protocolo.h"
#include "demonio/estado_global.h"
#include "demonio/acceso.h"
#include "demonio/confinar.h"
#include "demonio/pasarela.h"
#include "VMInstruction.h"
#include "scheduler.h"
#include "waiter.h"
#include "vm_output.h"
#include "logging.h"
#include "config.h"
#include "plugin_autoload.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

static void senal(int s) {
    if (s == SIGHUP) {
        atomic_store(&D.recargar_todo, true);
        if (D.despertar[1] >= 0) {
            char c = 'h';
            (void)!write(D.despertar[1], &c, 1);
        }
    } else {
        kdemonio_parar();
    }
}

// ============================================================================
// Carpetas y privilegios
// ============================================================================

static bool crear_dir(const char* ruta, mode_t modo, uid_t uid, gid_t gid, bool cambiar_dueno) {
    if (mkdir(ruta, modo) != 0 && errno != EEXIST) {
        fprintf(stderr, "kintsugi: could not create %s: %s\n", ruta, strerror(errno));
        return false;
    }
    if (cambiar_dueno && (chown(ruta, uid, gid) != 0 || chmod(ruta, modo) != 0)) {
        fprintf(stderr, "kintsugi: could not prepare %s: %s\n", ruta, strerror(errno));
        return false;
    }
    return true;
}

// El registro pasa al usuario del demonio. Su carpeta ya es de ese usuario,
// que pudo poner ahí un enlace a un archivo de root: solo se cede un archivo
// normal, con un único nombre y sin seguir enlaces.
static bool ceder_registro(const char* ruta, uid_t uid, gid_t gid) {
    int fd = open(ruta, O_PATH | O_NOFOLLOW | O_CLOEXEC);   // sin leerlo: ni bloquea ni pide permiso
    if (fd < 0 && errno == ENOENT) return true;   // lo crea el demonio al empezar
    struct stat st;
    bool normal = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1;
    bool ok = normal && fchownat(fd, "", uid, gid, AT_EMPTY_PATH) == 0;
    if (!ok) fprintf(stderr, "kintsugi: could not prepare %s: %s\n", ruta,
                     fd >= 0 && !normal ? "it is not a regular file with a single name" : strerror(errno));
    if (fd >= 0) close(fd);
    return ok;
}

// ¿devices.conf dice `devices = yes`? Lo pone quien instala un plugin que habla con un aparato conectado (una placa
// por USB). Sin el archivo, el demonio no escribe en /dev. Se lee una vez, al arrancar.
static bool dispositivos(void) {
    const char* ruta = D.op.rutas.dispositivos_conf;
    int fd = open(ruta, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT) return false;
    struct stat st;
    char texto[64] = "";
    uid_t dueno = D.op.rutas.prueba ? geteuid() : 0;
    bool vale = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == dueno && !(st.st_mode & 022) &&
                read(fd, texto, sizeof texto - 1) > 0 && !strcmp(texto, "devices = yes\n");
    if (fd >= 0) close(fd);
    if (!vale) fprintf(stderr, "kintsugi: %s: it must be a regular file that only %s can write, with one line  devices = yes\n",
                       ruta, dueno == 0 ? "root" : "this user");
    return vale;
}

// Las que se comparten para cambiarlas. El encierro no se amplía en marcha: una nueva vale para
// escribir desde el siguiente arranque.
static bool confinar(const char* const* carpetas, bool ejecutar) {
    KAcceso a;
    const char* suyas[KACCESO_CARPETAS_MAX + 1] = { NULL };
    size_t n = 0;
    kacceso_abrir(D.op.rutas.acceso, &a, NULL, 0);   // si no se puede leer lo dice accesos.c, y no hay ninguna
    for (size_t i = 0; i < a.n_carpetas; i++)
        if (a.carpetas[i].escribir) suyas[n++] = a.carpetas[i].carpeta;
    bool ok = kconfinar(carpetas, suyas, ejecutar, dispositivos());
    kacceso_liberar(&a);
    return ok;
}

// Con root: crea las carpetas con sus dueños y baja al usuario del demonio.
static bool preparar(void) {
    const KRutas* r = &D.op.rutas;
    if (geteuid() != 0) {
        if (D.op.usuario) {
            fprintf(stderr, "kintsugi: --user needs to start as root\n");
            return false;
        }
        if (!r->prueba) {
            // Sin root solo se puede usar lo que ya existe (instalado).
            return true;
        }
        // En las pruebas también se confina: así se ve si algo escribe fuera.
        return crear_dir(r->datos, 0700, 0, 0, false) && crear_dir(r->scripts, 0700, 0, 0, false) &&
               crear_dir(r->estado, 0700, 0, 0, false) && confinar((const char*[]){ r->datos, NULL }, true);
    }
    if (!D.op.usuario) {
        if (!r->prueba) {
            fprintf(stderr, "kintsugi: the daemon does not run scripts as root; use --user kintsugi\n");
            return false;
        }
        return crear_dir(r->datos, 0755, 0, 0, false) && crear_dir(r->scripts, 0755, 0, 0, false) &&
               crear_dir(r->estado, 0700, 0, 0, false);
    }
    struct passwd* pw = getpwnam(D.op.usuario);
    if (!pw) {
        fprintf(stderr, "kintsugi: user %s does not exist (create it with: useradd -r -s /usr/bin/nologin %s)\n",
                D.op.usuario, D.op.usuario);
        return false;
    }
    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid;
    // Los scripts y los tokens son de root; el estado, el registro y el
    // socket, del usuario del demonio.
    if (!crear_dir(r->datos, 0755, 0, 0, true) || !crear_dir(r->scripts, 0755, 0, 0, true) ||
        !crear_dir(r->estado, 0700, uid, gid, true) || !crear_dir(r->run, 0755, uid, gid, true) ||
        !crear_dir(r->log_dir, 0750, uid, gid, true)) return false;
    if (!ceder_registro(r->registro, uid, gid)) return false;
    if (setgroups(1, &gid) != 0 || setgid(gid) != 0 || setuid(uid) != 0) {
        fprintf(stderr, "kintsugi: could not switch to user %s: %s\n", D.op.usuario, strerror(errno));
        return false;
    }
    if (setuid(0) == 0) {
        fprintf(stderr, "kintsugi: the daemon still has root privileges; stopping\n");
        return false;
    }
    return confinar((const char*[]){ r->estado, r->run, r->log_dir, NULL }, false);
}

// ============================================================================
// Bucle principal
// ============================================================================

static void vaciar(int fd) {
    char buf[256];
    while (read(fd, buf, sizeof buf) > 0) {}
}

static void eventos_inotify(void) {
    char buf[8192] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (;;) {
        ssize_t n = read(D.ino_fd, buf, sizeof buf);
        if (n <= 0) return;
        for (char* p = buf; p < buf + n;) {
            struct inotify_event* e = (struct inotify_event*)p;
            if (e->len > 0) kscripts_evento(e->name, (e->mask & (IN_DELETE | IN_MOVED_FROM)) != 0);
            p += sizeof *e + e->len;
        }
    }
}

#define FIJOS 7   // los descriptores que no son conexiones

static void bucle(void) {
    long long ultimo_guardado = kahora_ms();
    struct pollfd* fds = NULL;
    size_t fds_cap = 0;
    while (!atomic_load(&D.parar)) {
        size_t n = FIJOS + 2 * D.n_conexiones;   // cada conexión y su terminal
        if (n > fds_cap) {
            struct pollfd* nuevo = realloc(fds, n * sizeof *fds);
            if (!nuevo) break;
            fds = nuevo;
            fds_cap = n;
        }
        fds[0] = (struct pollfd){ D.despertar[0], POLLIN, 0 };
        fds[1] = (struct pollfd){ D.aut[0], POLLIN, 0 };
        fds[2] = (struct pollfd){ D.ino_fd, POLLIN, 0 };
        fds[3] = (struct pollfd){ kprotocolo_escucha(), POLLIN, 0 };
        fds[4] = (struct pollfd){ kayudante_fd(), POLLIN, 0 };
        fds[5] = (struct pollfd){ kpantalla_fd(), POLLIN, 0 };
        fds[6] = (struct pollfd){ kterminales_fd(), POLLIN, 0 };
        size_t n_con = D.n_conexiones;
        for (size_t i = 0; i < n_con; i++) {
            KConexionD* c = D.conexiones[i];
            // Tras el final de lo que manda el cliente, su socket está siempre
            // listo para leer (y con POLLHUP si murió): si aún espera una
            // respuesta (polkit, un módulo, wait), poll volvería sin parar y el
            // bucle gastaría un núcleo entero. Con fd -1, poll no lo mira.
            // De quien se está cerrando tampoco se lee más.
            bool sin_leer = c->fin_entrada || c->cerrar;
            bool nada = sin_leer && !c->salida_len;
            short eventos = (short)((sin_leer ? 0 : POLLIN) | (c->salida_len ? POLLOUT : 0));
            fds[FIJOS + i] = (struct pollfd){ nada ? -1 : c->fd, eventos, 0 };
            fds[FIJOS + n_con + i] = kterminal_poll(c);
        }
        int r = poll(fds, FIJOS + 2 * n_con, 250);
        if (r < 0 && errno != EINTR) {
            LOG_ERROR("poll: %s", strerror(errno));
            break;
        }
        if (r > 0) {
            if (fds[0].revents) vaciar(D.despertar[0]);
            if (fds[1].revents) kprotocolo_resultados_aut();
            if (fds[2].revents) eventos_inotify();
            if (fds[4].revents) kayudante_leer();
            if (fds[5].revents) kpantalla_leer();   // antes que las conexiones: trae el PID de la app
            for (size_t i = 0; i < n_con; i++)
                if (fds[FIJOS + n_con + i].revents) kterminal_evento(fds[FIJOS + n_con + i].fd);
            if (fds[6].revents) kterminales_leer();   // después: al acabar una se cierra su descriptor
            // Las conexiones antes de aceptar nuevas (el array puede crecer).
            for (size_t i = 0; i < n_con; i++) {
                if (!fds[FIJOS + i].revents) continue;
                KConexionD* c = NULL;
                for (size_t j = 0; j < D.n_conexiones; j++)
                    if (D.conexiones[j]->fd == fds[FIJOS + i].fd) c = D.conexiones[j];
                if (!c) continue;
                bool colgado = fds[FIJOS + i].revents & (POLLHUP | POLLERR);
                if (!c->fin_entrada && !c->cerrar && (colgado || (fds[FIJOS + i].revents & POLLIN))) kprotocolo_leer(c);
                // Colgado y con respuestas por mandar: el envío falla y se cierra.
                if (colgado || (fds[FIJOS + i].revents & POLLOUT)) kprotocolo_escribir(c);
            }
            if (fds[3].revents) kprotocolo_aceptar();
        }
        if (atomic_exchange(&D.recargar_todo, false)) {
            LOG_INFO("SIGHUP: checking all the scripts again");
            kscripts_cargar_todos();
        }
        kencargos_atender();
        kscripts_revisar();
        kprotocolo_entregar_modulos();
        kscripts_liberar_zombis(false);
        kprotocolo_revisar();
        if (kahora_ms() - ultimo_guardado > 2000) {
            keg_guardar_si_cambio();
            ultimo_guardado = kahora_ms();
        }
    }
    free(fds);
}

// Cambió el estado global: al bucle del demonio (guardar) y al servicio de
// esperas (daemon.wait espera que cambie una clave sin ocupar un worker).
static void aviso_estado(void) {
    kdemonio_avisar();
    waiter_wake();
}

static bool tuberia(int p[2]) {
    return pipe2(p, O_NONBLOCK | O_CLOEXEC) == 0;
}

// Sin --gateway-user, el de gateway.conf. Si no vale, deja en aviso por qué y
// se arranca sin conexiones remotas.
static void leer_pasarela(char* aviso, size_t size) {
    if (D.op.pasarela_uid >= 0) return;
    char usuario[KPASARELA_USUARIO_MAX];
    uid_t dueno = D.op.rutas.prueba ? geteuid() : 0;
    if (kpasarela_conf_leer(D.op.rutas.pasarela_conf, dueno, usuario, aviso, size) != 1) return;
    D.op.pasarela_uid = kpasarela_uid(usuario);
    if (D.op.pasarela_uid < 0)
        snprintf(aviso, size, "%s: unknown user (and not root): %s", D.op.rutas.pasarela_conf, usuario);
}

int kdemonio_main(const KDemonioOpciones* opciones) {
    D.op = *opciones;
    D.arranque = time(NULL);
    if (D.op.permisos_prueba && !D.op.rutas.prueba) {
        fprintf(stderr, "kintsugi: --test-permissions can only be used with --data\n");
        return 2;
    }
    char aviso[PATH_MAX + 200] = "";
    leer_pasarela(aviso, sizeof aviso);   // antes de bajar de usuario
    kayudante_iniciar();                  // también
    kpantalla_iniciar();                  // y este
    kterminales_iniciar();
    if (!preparar()) return 1;

    D.log = fopen(D.op.rutas.registro, "ae");
    if (!D.log) fprintf(stderr, "kintsugi: could not open %s: %s\n", D.op.rutas.registro, strerror(errno));
    if (!tuberia(D.despertar) || !tuberia(D.aut)) {
        fprintf(stderr, "kintsugi: could not create the pipes\n");
        return 1;
    }
    log_init();
    klog_instalar();
    LOG_INFO("Kintsugi: daemon running (PID %d, user %d)", (int)getpid(), (int)getuid());
    if (aviso[0]) LOG_WARN("Without remote connections: %s", aviso);
    if (D.op.permisos_prueba) {
        kpolkit_modo_prueba(D.op.permisos_prueba);
        LOG_WARN("Test mode: authorizations answer \"%s\" without polkit", D.op.permisos_prueba);
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = senal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    char ruta_estado[PATH_MAX + 16];
    snprintf(ruta_estado, sizeof ruta_estado, "%s/global.json", D.op.rutas.estado);
    keg_iniciar(ruta_estado);
    keg_set_aviso(aviso_estado);
    kseries_cargar();
    kaccesos_version();   // apunta lo que se cambió con el demonio parado

    int codigo = 0;
    if (!kprotocolo_iniciar()) {
        codigo = 1;
        goto fin;
    }
    D.ino_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (D.ino_fd < 0 || inotify_add_watch(D.ino_fd, D.op.rutas.scripts,
                                          IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE) < 0)
        LOG_WARN("Not watching %s (%s): changes need SIGHUP", D.op.rutas.scripts, strerror(errno));

    // Plugins y VM después de bajar de root. El plugin `daemon` de los
    // scripts llega al demonio por el puente de la biblioteca.
    kdemonio_registrar(&kdemonio_local);
    if (kv_is_null(root)) root = dc_tree_new();
    plugin_load_directory(PLUGINS_DIR);

    vm_scheduler_init(16, 64);
    vm_scheduler_set_quiet(true);
    waiter_system_init();
    kscripts_cargar_todos();
    bucle();

    LOG_INFO("Stopping the daemon...");
    kscripts_detener_todos();
    waiter_system_shutdown();
    vm_scheduler_shutdown();
    kscripts_liberar_zombis(true);
    kdemonio_registrar(NULL);

fin:
    kprotocolo_cerrar_todo();
    kayudante_cerrar();
    kpantalla_cerrar();
    kterminales_cerrar();
    kaccesos_soltar();
    keg_cerrar();
    if (D.ino_fd >= 0) close(D.ino_fd);
    LOG_INFO("Daemon stopped");
    vm_output_set_hook(NULL, NULL);
    // El registro de DataCore vuelve a stdout antes de cerrar el archivo.
    LogConfig normal = { .min_level = log_get_level(), .show_timestamp = false,
                         .show_colors = false, .output = stdout };
    log_configure(&normal);
    klog_quitar();
    pthread_mutex_lock(&D.lock);
    kregistro_liberar(&D.registro);
    pthread_mutex_unlock(&D.lock);
    if (D.log) fclose(D.log);
    D.log = NULL;
    // La tubería de polkit se queda abierta: un hilo que aún espera a polkit
    // podría escribir en ella (el proceso termina enseguida).
    int despertar[2] = { D.despertar[0], D.despertar[1] };
    D.despertar[0] = D.despertar[1] = -1;
    close(despertar[0]);
    close(despertar[1]);
    return codigo;
}
