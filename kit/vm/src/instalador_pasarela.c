// La parte con root de la orden de la pasarela (kintsugi-installer gateway-...): deja kintsugi-gateway como
// servicio del sistema, con su usuario, su certificado y el permiso del demonio.
//
//   gateway-setup [--restart-daemon]   dice lo que hizo, una cosa por línea
//   gateway-renew same-key|new-key     otro certificado, sin cortar a nadie; con otra clave hay que emparejar otra vez
//   gateway-off
//   gateway-status                               una línea de JSON; no toca nada ni pide root
//
// Los programas se ejecutan por su ruta, sin shell y con un entorno propio. Con
// --data DIR (pruebas) todas las rutas del sistema (/usr/bin, /run, /etc...) se
// buscan dentro de DIR/root.
#define _GNU_SOURCE
#include "instalador.h"
#include "demonio/pasarela.h"
#include "demonio/token.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#define fallo kinstalador_fallo
#define SERVICIO "kintsugi-gateway"
#define CERT_DIAS 365
#if OPENSSL_VERSION_NUMBER >= 0x40100000L
#define LARGO_ASN1(s) ((int)ASN1_STRING_get_length(s))
#else
#define LARGO_ASN1(s) ASN1_STRING_length(s)
#endif

static const KRutas* R;

// ============================================================================
// El sistema: rutas, programas y el sistema de inicio
// ============================================================================

typedef struct { char ruta[PATH_MAX + 64]; } Ruta;

static Ruta en_sistema(const char* carpeta, const char* nombre) {
    Ruta r;
    snprintf(r.ruta, sizeof r.ruta, "%.*s%s%s%s%s", PATH_MAX - 1, R->prueba ? R->datos : "", R->prueba ? "/root" : "",
             carpeta, *nombre ? "/" : "", nombre);
    return r;
}

static bool existe(const char* ruta) {
    struct stat st;
    return lstat(ruta, &st) == 0;
}

// Ejecuta /usr/bin/ARGV0 (o el de otra carpeta del sistema) y espera. Sus errores
// salen por stderr (salvo callado); lo demás que dice, no. El código, o 127 si no está.
static int lanzar(const char* const argv[], bool callado) {
    static const char* const CARPETAS[] = { "/usr/bin", "/usr/sbin", "/bin", "/sbin" };
    Ruta programa;
    size_t i = 0;
    for (; i < sizeof CARPETAS / sizeof *CARPETAS; i++) {
        programa = en_sistema(CARPETAS[i], argv[0]);
        if (access(programa.ruta, X_OK) == 0) break;
    }
    if (i == sizeof CARPETAS / sizeof *CARPETAS) {
        fallo("%s is not in /usr/bin or /usr/sbin", argv[0]);
        return 127;
    }
    fflush(stdout);
    pid_t hijo = fork();
    if (hijo == 0) {
        int nulo = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nulo >= 0) {
            dup2(nulo, STDIN_FILENO);
            dup2(nulo, STDOUT_FILENO);
            if (callado) dup2(nulo, STDERR_FILENO);
        }
        char* const entorno[] = { "PATH=/usr/bin:/usr/sbin:/bin:/sbin", "LC_ALL=C", NULL };
        execve(programa.ruta, (char* const*)argv, entorno);
        _exit(127);
    }
    int estado = 0;
    while (hijo > 0 && waitpid(hijo, &estado, 0) < 0 && errno == EINTR) {}
    return hijo > 0 && WIFEXITED(estado) ? WEXITSTATUS(estado) : 126;
}
#define EJECUTAR(...) lanzar((const char* const[]){ __VA_ARGS__, NULL }, false)

typedef enum { INIT_NINGUNO, INIT_DINIT, INIT_SYSTEMD } Init;
static const char* const INIT_NOMBRES[] = { "none", "dinit", "systemd" };

static Init sistema_de_inicio(void) {
    if (existe(en_sistema("/run", "dinitctl").ruta)) return INIT_DINIT;
    return existe(en_sistema("/run/systemd", "system").ruta) ? INIT_SYSTEMD : INIT_NINGUNO;
}

// ¿Está instalado el archivo del servicio (lo trae la pasarela)?
static bool servicio_instalado(Init init) {
    static const char* const DINIT[] = { "/etc/dinit.d", "/run/dinit.d", "/usr/local/lib/dinit.d", "/lib/dinit.d",
                                         "/usr/lib/dinit.d", NULL };
    static const char* const SYSTEMD[] = { "/etc/systemd/system", "/run/systemd/system", "/usr/local/lib/systemd/system",
                                           "/lib/systemd/system", "/usr/lib/systemd/system", NULL };
    if (init == INIT_NINGUNO) return false;
    for (const char* const* c = init == INIT_DINIT ? DINIT : SYSTEMD; *c; c++)
        if (existe(en_sistema(*c, init == INIT_DINIT ? SERVICIO : SERVICIO ".service").ruta)) return true;
    return false;
}

static bool servicio_activado(Init init) {
    return (init == INIT_DINIT && existe(en_sistema("/etc/dinit.d/boot.d", SERVICIO).ruta)) ||
           (init == INIT_SYSTEMD && existe(en_sistema("/etc/systemd/system/multi-user.target.wants", SERVICIO ".service").ruta));
}

// El uid y el gid de la pasarela; false si no existe ese usuario.
static bool usuario_pasarela(uid_t* uid, gid_t* gid) {
    struct passwd* pw = NULL;
    if (!R->prueba) {
        pw = getpwnam(KPASARELA_USUARIO);
    } else {
        FILE* f = fopen(en_sistema("/etc", "passwd").ruta, "re");
        while (f && (pw = fgetpwent(f)) && strcmp(pw->pw_name, KPASARELA_USUARIO) != 0) {}
        if (f) fclose(f);
    }
    if (!pw) return false;
    *uid = pw->pw_uid;
    *gid = pw->pw_gid;
    return true;
}

// Un proceso kintsugi-gateway de su usuario. No se le pregunta al sistema de
// inicio: dinit solo contesta a root.
static bool en_marcha(void) {
    uid_t uid;
    gid_t gid;
    if (!usuario_pasarela(&uid, &gid)) return false;
    Ruta proc = en_sistema("/proc", "");
    DIR* d = opendir(proc.ruta);
    bool si = false;
    for (struct dirent* e; d && !si && (e = readdir(d));) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char ruta[sizeof proc.ruta + 280], nombre[32] = "";
        snprintf(ruta, sizeof ruta, "%s/%s/comm", proc.ruta, e->d_name);
        FILE* f = fopen(ruta, "re");
        if (!f) continue;
        struct stat st;
        // comm corta el nombre en 15 letras.
        si = fgets(nombre, sizeof nombre, f) && strncmp(nombre, SERVICIO, 15) == 0 && fstat(fileno(f), &st) == 0 &&
             st.st_uid == uid;
        fclose(f);
    }
    if (d) closedir(d);
    return si;
}

// ============================================================================
// El certificado
// ============================================================================

static Ruta ruta_pem(const char* nombre) {
    Ruta r;
    snprintf(r.ruta, sizeof r.ruta, "%s/%s", R->pasarela_dir, nombre);
    return r;
}

// "DNS:equipo,IP:192.168.1.5,...": el nombre del equipo y sus direcciones que se
// ven desde fuera (ni la propia ni las de enlace local).
static void nombres_del_equipo(char equipo[65], JsonBuf* san) {
    char nombre[256] = "";
    gethostname(nombre, sizeof nombre - 1);
    size_t n = strspn(nombre, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-");
    bool vale = n > 0 && n <= 64 && !nombre[n];
    snprintf(equipo, 65, "%.64s", vale ? nombre : SERVICIO);
    json_buf_printf(san, "DNS:%s", equipo);
    struct ifaddrs* lista = NULL;
    if (getifaddrs(&lista) != 0) return;
    for (struct ifaddrs* i = lista; i; i = i->ifa_next) {
        if (!i->ifa_addr || !(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        char texto[INET6_ADDRSTRLEN];
        const void* dir = NULL;
        int familia = i->ifa_addr->sa_family;
        if (familia == AF_INET) {
            const struct in_addr* a = &((const struct sockaddr_in*)(const void*)i->ifa_addr)->sin_addr;
            if (ntohl(a->s_addr) >> 16 != 0xA9FE) dir = a;   // 169.254.0.0/16
        } else if (familia == AF_INET6) {
            const struct in6_addr* a = &((const struct sockaddr_in6*)(const void*)i->ifa_addr)->sin6_addr;
            if (!IN6_IS_ADDR_LINKLOCAL(a)) dir = a;
        }
        if (dir && inet_ntop(familia, dir, texto, sizeof texto)) json_buf_printf(san, ",IP:%s", texto);
    }
    freeifaddrs(lista);
}

static bool extension(X509* cert, X509V3_CTX* ctx, int nid, const char* valor) {
    X509_EXTENSION* e = X509V3_EXT_conf_nid(NULL, ctx, nid, (char*)valor);
    bool ok = e && X509_add_ext(cert, e, -1);
    X509_EXTENSION_free(e);
    return ok;
}

// Autofirmado y solo para servir TLS: si alguien confía en él, no puede firmar otros.
static X509* certificado_nuevo(EVP_PKEY* clave, const char* equipo, const char* san) {
    X509* cert = X509_new();
    X509_NAME* nombre = X509_NAME_new();
    BIGNUM* serie = BN_new();
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, cert, cert, NULL, NULL, 0);
    bool ok = cert && nombre && serie && X509_set_version(cert, 2) &&
              BN_rand(serie, 127, BN_RAND_TOP_ONE, BN_RAND_BOTTOM_ANY) &&
              BN_to_ASN1_INTEGER(serie, X509_get_serialNumber(cert)) &&
              X509_NAME_add_entry_by_txt(nombre, "CN", MBSTRING_ASC, (const unsigned char*)equipo, -1, -1, 0) &&
              X509_set_subject_name(cert, nombre) && X509_set_issuer_name(cert, nombre) &&
              X509_gmtime_adj(X509_getm_notBefore(cert), -3600) &&   // el reloj del otro equipo puede ir atrasado
              X509_gmtime_adj(X509_getm_notAfter(cert), CERT_DIAS * 24L * 3600) && X509_set_pubkey(cert, clave) &&
              extension(cert, &ctx, NID_basic_constraints, "critical,CA:FALSE") &&
              extension(cert, &ctx, NID_key_usage, "critical,digitalSignature") &&
              extension(cert, &ctx, NID_ext_key_usage, "serverAuth") &&
              extension(cert, &ctx, NID_subject_key_identifier, "hash") &&
              extension(cert, &ctx, NID_subject_alt_name, san) && X509_sign(cert, clave, EVP_sha384());
    BN_free(serie);
    X509_NAME_free(nombre);
    if (ok) return cert;
    X509_free(cert);
    return NULL;
}

// La carpeta es de root: si fuera de la pasarela, podría cambiar lo que root escribe en ella.
static bool preparar_carpeta(void) {
    if (!R->prueba && mkdir(KINTSUGI_DIR_CONF, 0755) != 0 && errno != EEXIST) {
        fallo("%s: %s", KINTSUGI_DIR_CONF, strerror(errno));
        return false;
    }
    bool ok = mkdir(R->pasarela_dir, 0755) == 0 || errno == EEXIST;
    int fd = ok ? open(R->pasarela_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    ok = fd >= 0 && (geteuid() != 0 || fchown(fd, 0, 0) == 0) && fchmod(fd, 0755) == 0;
    if (!ok) fallo("%s: %s", R->pasarela_dir, strerror(errno));
    if (fd >= 0) close(fd);
    return ok;
}

// La clave, solo para el usuario de la pasarela.
static bool ceder_clave(const char* ruta, uid_t uid, gid_t gid) {
    int fd = open(ruta, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    bool normal = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1;
    bool ok = normal && fchmod(fd, 0600) == 0 && (geteuid() != 0 || fchown(fd, uid, gid) == 0);
    if (!ok) fallo("%s: %s", ruta, fd >= 0 && !normal ? "it is not a regular file with a single name" : strerror(errno));
    if (fd >= 0) close(fd);
    return ok;
}

static bool escribir_pem(const char* ruta, EVP_PKEY* clave, X509* cert, char* err, size_t err_size) {
    char* pem = NULL;
    size_t largo = 0;
    FILE* f = open_memstream(&pem, &largo);
    bool ok = f && (cert ? PEM_write_X509(f, cert) : PEM_write_PrivateKey(f, clave, NULL, NULL, 0, NULL, NULL));
    if (f) fclose(f);
    if (!ok) snprintf(err, err_size, "%s: could not write it", ruta);
    ok = ok && kescribir_atomico(ruta, pem, largo, cert ? 0644 : 0600, err, err_size);
    if (pem) explicit_bzero(pem, largo);
    free(pem);
    return ok;
}

// Sin esto, OpenSSL la pediría por la terminal.
static int sin_contrasena(char* buf, int n, int escribir, void* ud) {
    (void)buf; (void)n; (void)escribir; (void)ud;
    return -1;
}

// La clave que ya hay. La carpeta es de root, pero el archivo es de la pasarela.
static EVP_PKEY* leer_clave(void) {
    Ruta ruta = ruta_pem("key.pem");
    int fd = open(ruta.ruta, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    FILE* f = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 ? fdopen(fd, "r") : NULL;
    if (!f && fd >= 0) close(fd);
    EVP_PKEY* clave = f ? PEM_read_PrivateKey(f, NULL, sin_contrasena, NULL) : NULL;
    if (f) fclose(f);
    if (!clave) fallo("%s cannot be read: make a new key with  renew --new-key", ruta.ruta);
    return clave;
}

// ¿Lo hizo crear_certificado? Uno de una autoridad no se cambia por uno propio.
static bool es_propio(void) {
    FILE* f = fopen(ruta_pem("cert.pem").ruta, "re");
    X509* cert = f ? PEM_read_X509(f, NULL, NULL, NULL) : NULL;
    if (f) fclose(f);
    bool propio = !cert || X509_NAME_cmp(X509_get_subject_name(cert), X509_get_issuer_name(cert)) == 0;
    X509_free(cert);
    return propio;
}

static bool crear_certificado(bool misma_clave) {
    char equipo[65], err[PATH_MAX + 128] = "could not create the certificate";
    JsonBuf san;
    json_buf_init(&san);
    nombres_del_equipo(equipo, &san);
    EVP_PKEY* clave = misma_clave ? leer_clave() : EVP_EC_gen("P-384");
    if (misma_clave && !clave) {
        json_buf_free(&san);
        return false;
    }
    X509* cert = clave && san.data ? certificado_nuevo(clave, equipo, san.data) : NULL;
    // La clave primero: con un certificado y sin su clave, setup no sabría si es de otro.
    bool ok = cert && (misma_clave || escribir_pem(ruta_pem("key.pem").ruta, clave, NULL, err, sizeof err)) &&
              escribir_pem(ruta_pem("cert.pem").ruta, NULL, cert, err, sizeof err);
    if (ok) printf("Created a certificate for one year (%s)\n", san.data);
    else fallo("%s", err);
    X509_free(cert);
    EVP_PKEY_free(clave);
    json_buf_free(&san);
    return ok;
}

// ============================================================================
// gateway-setup
// ============================================================================

static bool crear_usuario(uid_t* uid, gid_t* gid) {
    if (!usuario_pasarela(uid, gid)) {
        static const char* const SHELLS[] = { "/usr/bin/nologin", "/usr/sbin/nologin", "/sbin/nologin", "/bin/false" };
        size_t i = 0;
        while (i < 3 && !existe(en_sistema(SHELLS[i], "").ruta)) i++;
        int r = EJECUTAR("useradd", "-r", "-M", "-d", "/", "-s", SHELLS[i], KPASARELA_USUARIO);
        if (r != 0 || !usuario_pasarela(uid, gid)) {
            fallo("could not create the user %s (useradd gave %d)", KPASARELA_USUARIO, r);
            return false;
        }
        printf("Created the user %s, without a shell or a password\n", KPASARELA_USUARIO);
    }
    if (*uid != 0) return true;
    fallo("the user %s is root", KPASARELA_USUARIO);
    return false;
}

static bool escribir_conf(void) {
    char usuario[KPASARELA_USUARIO_MAX], err[PATH_MAX + 200];
    uid_t dueno = R->prueba ? geteuid() : 0;
    if (kpasarela_conf_leer(R->pasarela_conf, dueno, usuario, NULL, 0) == 1 && strcmp(usuario, KPASARELA_USUARIO) == 0)
        return true;
    static const char TEXTO[] = "# Only this user opens remote connections in kintsugid\n"
                                "gateway_user = " KPASARELA_USUARIO "\n";
    if (!kescribir_atomico(R->pasarela_conf, TEXTO, strlen(TEXTO), 0644, err, sizeof err)) {
        fallo("%s", err);
        return false;
    }
    printf("The daemon will accept remote connections from the gateway\n");
    return true;
}

// Una orden del sistema de inicio que tiene que ir bien.
static bool paso(int codigo, const char* que) {
    if (codigo != 0) fallo("could not %s (code %d)", que, codigo);
    return codigo == 0;
}

// La pasarela se para antes de tocar el demonio (un servicio de una versión
// anterior depende de él y no lo dejaría parar). Lo que se para se vuelve a
// arrancar siempre, aunque algo falle en medio.
static bool arrancar(Init init, bool reiniciar_demonio) {
    const char* ctl = init == INIT_DINIT ? "dinitctl" : "systemctl";
    bool estaba = en_marcha(), ok = true;
    if (init == INIT_SYSTEMD && !paso(EJECUTAR(ctl, "daemon-reload"), "reload systemd")) return false;
    if (estaba && reiniciar_demonio)
        ok = paso(EJECUTAR(ctl, "stop", SERVICIO), "stop the service " SERVICIO);
    if (ok && reiniciar_demonio) {
        ok = paso(EJECUTAR(ctl, "stop", "kintsugi"), "stop the daemon");
        ok = paso(EJECUTAR(ctl, "start", "kintsugi"), "start the daemon") && ok;
        if (ok) printf("Restarted the daemon\n");
    }
    if (!ok && !estaba) return false;
    // Por si el archivo del servicio cambió. Si dinit aún no lo tenía cargado
    // falla, y da igual: lo lee al arrancarlo.
    if (init == INIT_DINIT) lanzar((const char* const[]){ ctl, "reload", SERVICIO, NULL }, true);
    if (ok && !servicio_activado(init)) {
        ok = paso(EJECUTAR(ctl, "enable", SERVICIO), "enable the service " SERVICIO);
        if (ok) printf("The gateway will start with the computer\n");
    }
    if (!paso(EJECUTAR(ctl, "start", SERVICIO), "start the service " SERVICIO)) return false;
    // El servicio se da por arrancado al lanzarlo: que siga en pie un momento después.
    struct timespec rato = { .tv_nsec = 400 * 1000 * 1000 };
    nanosleep(&rato, NULL);
    if (!en_marcha()) {
        fallo("the gateway ended as soon as it started. To see why:  sudo %s " SERVICIO,
              init == INIT_DINIT ? "dinitctl catlog" : "journalctl -u");
        return false;
    }
    printf("The gateway is running on port 7443\n");
    return ok;
}

static int preparar_pasarela(bool reiniciar_demonio) {
    Init init = sistema_de_inicio();
    if (init == INIT_NINGUNO) return fallo("neither dinit nor systemd is running: start kintsugi-gateway yourself");
    if (!servicio_instalado(init))
        return fallo("the service " SERVICIO " is not installed for %s: install the gateway first",
                     INIT_NOMBRES[init]);
    uid_t uid;
    gid_t gid;
    if (!crear_usuario(&uid, &gid) || !preparar_carpeta()) return 1;
    bool hay_cert = existe(ruta_pem("cert.pem").ruta), hay_clave = existe(ruta_pem("key.pem").ruta);
    if (hay_cert && !hay_clave)
        return fallo("%s has a cert.pem without its key.pem: put it there, or make new ones with  "
                     "renew --new-key", R->pasarela_dir);
    if (!hay_cert && !crear_certificado(false)) return 1;
    if (!ceder_clave(ruta_pem("key.pem").ruta, uid, gid) || !escribir_conf()) return 1;
    return arrancar(init, reiniciar_demonio) ? 0 : 1;
}

// ============================================================================
// gateway-renew
// ============================================================================

// La pasarela lee el certificado nuevo con SIGHUP y no corta a nadie: tampoco a quien lo pide
// desde otro equipo, que está conectado por ella.
static int renovar(bool misma_clave) {
    uid_t uid;
    gid_t gid;
    if (!existe(ruta_pem("cert.pem").ruta)) return fallo("there is no certificate yet: setup makes it");
    if (!es_propio()) return fallo("the certificate was not made by kintsugictl: renew it where you got it, and then restart the gateway");
    if (!usuario_pasarela(&uid, &gid)) return fallo("there is no user %s: setup makes it", KPASARELA_USUARIO);
    if (!preparar_carpeta() || !crear_certificado(misma_clave) || !ceder_clave(ruta_pem("key.pem").ruta, uid, gid)) return 1;
    if (!en_marcha()) return 0;
    int codigo = sistema_de_inicio() == INIT_DINIT ? EJECUTAR("dinitctl", "signal", "HUP", SERVICIO)
                                                   : EJECUTAR("systemctl", "kill", "--kill-whom=main", "--signal=HUP", SERVICIO);
    if (!paso(codigo, "tell the gateway to read it: restart the service " SERVICIO)) return 1;
    printf("The gateway uses it now, without closing any connection\n");
    return 0;
}

// ============================================================================
// gateway-off y gateway-status
// ============================================================================

static int apagar(void) {
    Init init = sistema_de_inicio();
    const char* ctl = init == INIT_DINIT ? "dinitctl" : "systemctl";
    bool ok = true;
    if (servicio_activado(init)) {
        ok = paso(EJECUTAR(ctl, "disable", SERVICIO), "disable the service " SERVICIO);
        if (ok) printf("The gateway does not start with the computer\n");
    }
    if (servicio_instalado(init)) {
        bool parada = paso(EJECUTAR(ctl, "stop", SERVICIO), "stop the service " SERVICIO);
        if (parada) printf("The gateway is stopped\n");
        ok = ok && parada;
    }
    // Aunque lo otro fallara: sin él, el demonio no acepta a la pasarela desde su próximo arranque.
    if (unlink(R->pasarela_conf) != 0 && errno != ENOENT) return fallo("%s: %s", R->pasarela_conf, strerror(errno));
    return ok ? 0 : 1;
}

// "certificate":{"expires":...,"fingerprint":"...","names":["equipo","192.168.1.5"]}
static void certificado_json(JsonBuf* b) {
    FILE* f = fopen(ruta_pem("cert.pem").ruta, "re");
    X509* cert = f ? PEM_read_X509(f, NULL, NULL, NULL) : NULL;
    if (f) fclose(f);
    unsigned char sha[EVP_MAX_MD_SIZE];
    unsigned int largo = 0;
    struct tm fin;
    memset(&fin, 0, sizeof fin);
    if (!cert || !X509_digest(cert, EVP_sha256(), sha, &largo) || !ASN1_TIME_to_tm(X509_get0_notAfter(cert), &fin)) {
        json_buf_puts(b, "null");
        X509_free(cert);
        return;
    }
    json_buf_printf(b, "{\"expires\":%lld,\"fingerprint\":\"", (long long)timegm(&fin));
    for (unsigned int i = 0; i < largo; i++) json_buf_printf(b, "%02x", sha[i]);
    json_buf_puts(b, "\",\"names\":[");
    GENERAL_NAMES* nombres = X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
    bool primero = true;
    for (int i = 0; i < sk_GENERAL_NAME_num(nombres); i++) {
        const GENERAL_NAME* n = sk_GENERAL_NAME_value(nombres, i);
        char texto[256] = "";
        if (n->type == GEN_DNS) {
            snprintf(texto, sizeof texto, "%.*s", LARGO_ASN1(n->d.dNSName),
                     (const char*)ASN1_STRING_get0_data(n->d.dNSName));
        } else if (n->type == GEN_IPADD) {
            int bytes = LARGO_ASN1(n->d.iPAddress);
            if (bytes == 4 || bytes == 16)
                inet_ntop(bytes == 4 ? AF_INET : AF_INET6, ASN1_STRING_get0_data(n->d.iPAddress), texto, sizeof texto);
        }
        if (!texto[0]) continue;
        if (!primero) json_buf_puts(b, ",");
        primero = false;
        json_put_string(b, texto);
    }
    GENERAL_NAMES_free(nombres);
    X509_free(cert);
    json_buf_puts(b, "]}");
}

static int estado(void) {
    Init init = sistema_de_inicio();
    uid_t uid;
    gid_t gid;
    char usuario[KPASARELA_USUARIO_MAX], err[PATH_MAX + 200] = "";
    int conf = kpasarela_conf_leer(R->pasarela_conf, R->prueba ? geteuid() : 0, usuario, err, sizeof err);
    JsonBuf b;
    json_buf_init(&b);
    json_buf_printf(&b, "{\"init\":\"%s\",\"installed\":%s,\"enabled\":%s,\"running\":%s,\"user\":%s,\"gateway_user\":",
                    INIT_NOMBRES[init], servicio_instalado(init) ? "true" : "false",
                    servicio_activado(init) ? "true" : "false", en_marcha() ? "true" : "false",
                    usuario_pasarela(&uid, &gid) ? "true" : "false");
    if (conf == 1) json_put_string(&b, usuario);
    else json_buf_puts(&b, "null");
    json_buf_puts(&b, ",\"problem\":");
    if (conf < 0) json_put_string(&b, err);
    else json_buf_puts(&b, "null");
    json_buf_puts(&b, ",\"certificate\":");
    certificado_json(&b);
    json_buf_puts(&b, "}");
    printf("%s\n", b.data ? b.data : "{}");
    json_buf_free(&b);
    return 0;
}

int kinstalador_pasarela(const KRutas* r, const char* orden, int argc, char** argv) {
    R = r;
    bool reiniciar = false, setup = strcmp(orden, "gateway-setup") == 0;
    if (strcmp(orden, "gateway-renew") == 0) {
        bool misma = argc == 1 && strcmp(argv[0], "same-key") == 0;
        if (!misma && !(argc == 1 && strcmp(argv[0], "new-key") == 0)) return fallo("usage: gateway-renew same-key|new-key");
        return renovar(misma);
    }
    for (int i = 0; i < argc; i++) {
        if (setup && strcmp(argv[i], "--restart-daemon") == 0) reiniciar = true;
        else return fallo("%s: unknown argument: %s", orden, argv[i]);
    }
    if (setup) return preparar_pasarela(reiniciar);
    if (strcmp(orden, "gateway-off") == 0) return apagar();
    if (strcmp(orden, "gateway-status") == 0) return estado();
    return fallo("unknown command: %s", orden);
}
