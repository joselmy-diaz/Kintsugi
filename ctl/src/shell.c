// Shell interactiva: kintsugictl sin archivos.
//
// Cada entrada se compila y su bytecode se añade al final del de una única
// VM, que sigue desde ahí. Como los saltos son relativos y las funciones
// guardan su posición en ese mismo bytecode, las variables y las funciones
// de una línea siguen valiendo en las siguientes.
#define _GNU_SOURCE
#include "utils/string_utils.h"
#include "main.h"
#include "Scanner.h"
#include "Parser.h"
#include "Modules.h"
#include "terminal.h"
#include "vm_runner.h"
#include "VMInstruction.h"
#include "utils/json.h"
#include <ctype.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>

#include "logo.h"

#ifdef KINTSUGI_EDITLINE
#include <editline/readline.h>
#include <langinfo.h>
#include <locale.h>
#endif

#define T_MAGENTA "\x1b[35m"

static volatile sig_atomic_t g_interrumpir = 0;
static bool g_tty = false;

// ============================================================================
// Mostrar valores
// ============================================================================

static void mostrar_valor(KValue v, int profundidad);

typedef struct {
    int profundidad;
    bool primero;
} Visita;

static bool mostrar_campo(const char* clave, KValue valor, void* ud) {
    Visita* vis = ud;
    printf("%s%s%s%s: ", vis->primero ? "" : ", ", tc(T_CIAN), clave, tc(T_RESET));
    mostrar_valor(valor, vis->profundidad + 1);
    vis->primero = false;
    return true;
}

static void mostrar_valor(KValue v, int profundidad) {
    if (profundidad > 4) {
        printf("%s…%s", tc(T_GRIS), tc(T_RESET));
    } else if (kv_is_null(v)) {
        printf("%snull%s", tc(T_GRIS), tc(T_RESET));
    } else if (kv_is_bool(v)) {
        printf("%s%s%s", tc(T_MAGENTA), kv_is_true(v) ? "true" : "false", tc(T_RESET));
    } else if (kv_is_number(v)) {
        char n[KV_NUMBER_TEXT_MAX];
        vm_concat_text(v, n, sizeof n);   // los enteros, exactos
        printf("%s%s%s", tc(T_AMARILLO), n, tc(T_RESET));
    } else if (dc_is_string(v)) {
        JsonBuf b;
        json_buf_init(&b);
        json_write(&b, v);
        printf("%s%s%s", tc(T_VERDE), b.data ? b.data : "\"\"", tc(T_RESET));
        json_buf_free(&b);
    } else if (dc_is_array(v)) {
        uint32_t n = dc_array_len(v);
        printf("[");
        for (uint32_t i = 0; i < n && i < 50; i++) {
            if (i) printf(", ");
            mostrar_valor(dc_array_get(v, i), profundidad + 1);
        }
        if (n > 50) printf(", %s… (%u more)%s", tc(T_GRIS), n - 50, tc(T_RESET));
        printf("]");
    } else if (dc_is_dict(v) && !vm_is_closure(v)) {
        Visita vis = { profundidad, true };
        printf("{");
        dc_dict_foreach(v, mostrar_campo, &vis);
        printf("}");
    } else {
        printf("%s<function>%s", tc(T_CIAN), tc(T_RESET));
    }
}

// ============================================================================
// Entrada: líneas, continuación y señales
// ============================================================================

// Cuántos (, [ y { quedan abiertos (fuera de textos y comentarios).
static int abiertos(const char* s) {
    int nivel = 0;
    char comilla = 0;
    for (const char* p = s; *p; p++) {
        if (comilla) {
            if (*p == '\\' && p[1]) p++;
            else if (*p == comilla) comilla = 0;
        } else if (*p == '"' || *p == '\'' || *p == '`') {
            comilla = *p;
        } else if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') p++;
            if (!*p) break;
        } else if (*p == '(' || *p == '[' || *p == '{') {
            nivel++;
        } else if (*p == ')' || *p == ']' || *p == '}') {
            nivel--;
        }
    }
    return nivel;
}

static bool g_utf8 = true;   // false: el prompt, en ASCII

static void al_interrumpir(int s) {
    (void)s;
    g_interrumpir = 1;
}

#ifdef KINTSUGI_EDITLINE
static char* historia_ruta(void) {
    const char* home = getenv("HOME");
    if (!home) return NULL;
    char* ruta = NULL;
    if (asprintf(&ruta, "%s/.kintsugi_history", home) < 0) return NULL;
    return ruta;
}

// Una línea por entrada. Con read_history y write_history no: libedit usa un formato
// suyo, y no leería (y al salir borraría) el historial que ya hay.
static void historia_leer(const char* ruta) {
    FILE* f = fopen(ruta, "r");
    if (!f) return;
    char* linea = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&linea, &cap, f)) > 0) {
        if (linea[n - 1] == '\n') linea[n - 1] = '\0';
        if (*linea) add_history(linea);
    }
    free(linea);
    fclose(f);
}

static void historia_guardar(const char* ruta) {
    int fd = open(ruta, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    FILE* f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f) {
        if (fd >= 0) close(fd);
        return;
    }
    for (int i = 0; i < history_length; i++) {
        HIST_ENTRY* e = history_get(history_base + i);
        if (e && e->line) fprintf(f, "%s\n", e->line);
    }
    fclose(f);
}
#endif

// Lee una línea. NULL al terminar la entrada (Ctrl+D).
static char* leer_linea(bool continuacion) {
    char prompt[64];
    if (g_tty) {
        // \001 y \002 marcan lo que no ocupa sitio (para libedit).
        snprintf(prompt, sizeof prompt, "\001%s\002%s\001%s\002 ",
                 tc(continuacion ? T_GRIS : T_CIAN), continuacion ? (g_utf8 ? "  ·" : "  .") : g_utf8 ? "❯" : ">", tc(T_RESET));
    } else {
        prompt[0] = '\0';
    }
#ifdef KINTSUGI_EDITLINE
    if (g_tty) return readline(prompt);
#endif
    if (g_tty) {
        fputs(prompt, stdout);
        fflush(stdout);
    }
    char* linea = NULL;
    size_t cap = 0;
    ssize_t n = getline(&linea, &cap, stdin);
    if (n < 0) {
        free(linea);
        return NULL;
    }
    linea[strcspn(linea, "\n")] = '\0';
    return linea;
}

// ============================================================================
// Compilar y ejecutar
// ============================================================================

typedef struct {
    VM* vm;
    KValue programa;   // buffer con todo el bytecode de la sesión
    KValue meta;       // "file": para las rutas relativas de !# include
} Sesion;

// Manda stdout y stderr a /dev/null (para callar al parser) y los devuelve.
typedef struct {
    int out, err;
} Silencio;

static Silencio callar(void) {
    fflush(stdout);
    fflush(stderr);
    Silencio g = { dup(STDOUT_FILENO), dup(STDERR_FILENO) };
    int nulo = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (nulo >= 0) {
        dup2(nulo, STDOUT_FILENO);
        dup2(nulo, STDERR_FILENO);
        close(nulo);
    }
    return g;
}

static void hablar(Silencio g) {
    fflush(stdout);
    fflush(stderr);
    if (g.out >= 0) {
        dup2(g.out, STDOUT_FILENO);
        close(g.out);
    }
    if (g.err >= 0) {
        dup2(g.err, STDERR_FILENO);
        close(g.err);
    }
}

// Compila un trozo. silencioso: sin mensajes de error (para probar si una
// entrada es una expresión). NULL si no compila.
static DcBuffer* compilar(Sesion* s, const char* codigo, bool silencioso) {
    KValue fuente = dc_buffer_new(strlen(codigo) + 2);
    dc_buffer_write(fuente, codigo, strlen(codigo) + 1);
    Silencio g = { -1, -1 };
    if (silencioso) g = callar();
    dc_dict_put(s->meta, "tokens", KV_NULL);
    scannerAr(s->meta, fuente);
    parserFunctionBase(s->vm->function_count);
    modules_set_shell(true);   // lo que se escribe a mano: fs, vm... sin import
    DcBuffer* bc = parserManage(s->meta);
    modules_set_shell(false);
    if (silencioso) hablar(g);
    dc_release(fuente);
    return bc;
}

// Deja la VM lista para la siguiente entrada aunque la anterior fallara.
static void vm_limpiar(VM* vm) {
    while (vm->call_depth > 0) vm_leave_function(vm, KV_NULL);
    vm_error_reset(vm);
    for (size_t i = 0; i < vm->sp; i++) dc_release(vm->stack[i]);
    vm->sp = 0;
}

// Añade el bytecode al programa y lo ejecuta. false si hubo un error.
static bool ejecutar(Sesion* s, DcBuffer* bc) {
    DcBuffer* prog = dc_buffer_ptr(s->programa);
    size_t inicio = prog->head;
    dcb_write(prog, bc->buffer, bc->head);
    parserRelease();   // también libera bc
    VM* vm = s->vm;
    vm->pc = inicio;
    vm->running = true;
    g_interrumpir = 0;
    // De 1024 en 1024 instrucciones: entre tandas se mira Ctrl+C.
    while (vm->running && vm->pc < prog->head && !g_interrumpir) {
        if (!vm_execute_run(vm, 1024, prog->head, VM_NO_DEPTH)) break;
        dc_collect_check();
    }
    bool ok = vm->pc >= prog->head && !g_interrumpir;
    if (g_interrumpir) printf("\n%s⏹ Interrupted%s\n", tc(T_AMARILLO), tc(T_RESET));
    vm->pc = prog->head;
    vm_limpiar(vm);
    fflush(stdout);
    return ok;
}

static bool es_palabra(const char* s, const char* palabra) {
    size_t n = strlen(palabra);
    return strncmp(s, palabra, n) == 0 && !isalnum((unsigned char)s[n]) && s[n] != '_';
}

// ¿Puede ser una expresión cuyo valor mostrar? (si no compila como tal, se
// ejecuta tal cual).
static bool parece_expresion(const char* s) {
    static const char* const instrucciones[] = { "var", "let", "const", "if", "else", "for", "while",
                                                  "function", "return", "break", "continue", "import",
                                                  "charget", NULL };
    if (s[0] == '!' || s[0] == '}') return false;
    for (int i = 0; instrucciones[i]; i++)
        if (es_palabra(s, instrucciones[i])) return false;
    size_t n = strlen(s);
    return n > 0 && s[n - 1] != '}';
}

static void ejecutar_codigo(Sesion* s, char* codigo) {
    // Sin espacios al final ni el ';' final (se pone después).
    size_t n = strlen(codigo);
    while (n > 0 && isspace((unsigned char)codigo[n - 1])) codigo[--n] = '\0';
    char* inicio = codigo;
    while (isspace((unsigned char)*inicio)) inicio++;
    if (!*inicio) return;

    if (parece_expresion(inicio)) {
        char* sin_pc = strdup(inicio);
        size_t m = strlen(sin_pc);
        while (m > 0 && sin_pc[m - 1] == ';') sin_pc[--m] = '\0';
        char* envuelto = NULL;
        if (m > 0 && asprintf(&envuelto, "_ = (%s);", sin_pc) >= 0) {
            DcBuffer* bc = compilar(s, envuelto, true);
            free(envuelto);
            if (bc) {
                free(sin_pc);
                if (ejecutar(s, bc)) {
                    KValue v = dc_dict_get(s->vm->globals, "_");
                    if (!kv_is_null(v)) {
                        printf("%s←%s ", tc(T_GRIS), tc(T_RESET));
                        mostrar_valor(v, 0);
                        printf("\n");
                    }
                }
                return;
            }
        }
        free(sin_pc);
    }
    char* final = NULL;
    char ultimo = inicio[strlen(inicio) - 1];
    if (asprintf(&final, "%s%s", inicio, ultimo == ';' || ultimo == '}' ? "" : ";") < 0) return;
    DcBuffer* bc = compilar(s, final, false);
    free(final);
    if (bc) ejecutar(s, bc);
}

// ============================================================================
// Órdenes de la shell (.help, .vars...)
// ============================================================================

static void ayuda(void) {
    printf("\n  %sType Kintsugi code and press Enter.%s If a line leaves a (, [ or {\n"
           "  open, the shell waits until you close it. The value of an expression is\n"
           "  shown and kept in %s_%s.\n\n",
           tc(T_NEGRITA), tc(T_RESET), tc(T_CIAN), tc(T_RESET));
    printf("  %s.help%s             this help\n", tc(T_CIAN), tc(T_RESET));
    printf("  %s.vars%s             defined variables\n", tc(T_CIAN), tc(T_RESET));
    printf("  %s.load%s file        run a .pz in this session\n", tc(T_CIAN), tc(T_RESET));
    printf("  %s.clear%s            clear the screen\n", tc(T_CIAN), tc(T_RESET));
    printf("  %s.exit%s             quit (also Ctrl+D)\n\n", tc(T_CIAN), tc(T_RESET));
    printf("  %sCtrl+C stops what is running. ↑ and ↓ browse the history.%s\n\n",
           tc(T_GRIS), tc(T_RESET));
}

static bool mostrar_variable(const char* clave, KValue valor, void* ud) {
    int* n = ud;
    if (strcmp(clave, "_") == 0) return true;
    if (kv_type(valor) == TYPE_USER_FUNCTION || !kv_is_null(vm_closure_function(valor)))
        return true;   // las funciones no son variables
    printf("  %s%s%s = ", tc(T_CIAN), clave, tc(T_RESET));
    mostrar_valor(valor, 1);
    printf("\n");
    (*n)++;
    return true;
}

static void cargar(Sesion* s, const char* archivo) {
    while (isspace((unsigned char)*archivo)) archivo++;
    if (!*archivo) {
        printf("%s✖%s usage: .load file.pz\n", tc(T_ROJO), tc(T_RESET));
        return;
    }
    char real[PATH_MAX];
    if (!realpath(archivo, real)) {
        printf("%s✖%s %s: %s\n", tc(T_ROJO), tc(T_RESET), archivo, strerror(errno));
        return;
    }
    KValue fuente = dc_buffer_new(4096);
    if (!dc_buffer_read_file(fuente, real)) {
        printf("%s✖%s could not read %s\n", tc(T_ROJO), tc(T_RESET), real);
        dc_release(fuente);
        return;
    }
    dc_buffer_write(fuente, "", 1);
    KValue nombre = dc_string_new(real);
    dc_dict_put(s->meta, "file", nombre);
    dc_release(nombre);
    dc_dict_put(s->meta, "tokens", KV_NULL);
    scannerAr(s->meta, fuente);
    parserFunctionBase(s->vm->function_count);
    DcBuffer* bc = parserManage(s->meta);
    dc_release(fuente);
    if (bc && ejecutar(s, bc)) printf("%s✔%s %s loaded\n", tc(T_VERDE), tc(T_RESET), archivo);
    // Las rutas relativas vuelven a ser las de la carpeta actual.
    char cwd[PATH_MAX], falso[PATH_MAX + 16];
    snprintf(falso, sizeof falso, "%s/shell.pz", getcwd(cwd, sizeof cwd) ? cwd : ".");
    nombre = dc_string_new(falso);
    dc_dict_put(s->meta, "file", nombre);
    dc_release(nombre);
}

// true si la entrada era una orden de la shell. *salir: pidió salir.
static bool orden(Sesion* s, const char* linea, bool* salir) {
    while (isspace((unsigned char)*linea)) linea++;
    if (!strcmp(linea, "exit") || !strcmp(linea, ".exit")) {
        *salir = true;
        return true;
    }
    if (linea[0] != '.') return false;
    if (!strcmp(linea, ".help")) ayuda();
    else if (!strcmp(linea, ".clear")) printf("\x1b[H\x1b[2J");
    else if (!strcmp(linea, ".vars")) {
        int n = 0;
        dc_dict_foreach(s->vm->globals, mostrar_variable, &n);
        if (n == 0) printf("  %s(none yet)%s\n", tc(T_GRIS), tc(T_RESET));
    } else if (!strncmp(linea, ".load", 5) && (linea[5] == ' ' || linea[5] == '\0')) cargar(s, linea + 5);
    else printf("%s✖%s unknown command %s; type %s.help%s\n", tc(T_ROJO), tc(T_RESET), linea,
                tc(T_CIAN), tc(T_RESET));
    return true;
}

// ============================================================================
// Bucle
// ============================================================================

int Shell(KValue thisApp) {
    (void)thisApp;
    g_tty = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    vm_runner_init();
    parserAllFunctionsNamed(true);

    Sesion s = { 0 };
    s.programa = dc_buffer_new(4096);
    s.meta = dc_tree_new();
    char cwd[PATH_MAX], falso[PATH_MAX + 16];
    snprintf(falso, sizeof falso, "%s/shell.pz", getcwd(cwd, sizeof cwd) ? cwd : ".");
    KValue nombre = dc_string_new(falso);
    dc_dict_put(s.meta, "file", nombre);
    dc_release(nombre);
    // Una VM para toda la sesión; empieza con un programa vacío.
    uint8_t nada = 0;
    dc_buffer_write(s.programa, &nada, 1);
    s.vm = vm_runner_create(dc_buffer_ptr(s.programa), "shell");
    dc_buffer_ptr(s.programa)->head = 0;
    if (!s.vm) {
        fprintf(stderr, "❌ Could not create the shell VM\n");
        dc_release(s.programa);
        dc_release(s.meta);
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = al_interrumpir;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, NULL);

    char* historia = NULL;
    if (g_tty) {
        printf("\n");
        kintsugi_logo(stdout);
        printf("\n  %s金継ぎ%s interactive shell\n", tc(T_NEGRITA), tc(T_RESET));
        printf("  %sType %s.help%s%s to see the commands · Ctrl+D to quit%s\n\n", tc(T_GRIS),
               tc(T_CIAN), tc(T_RESET), tc(T_GRIS), tc(T_RESET));
#ifdef KINTSUGI_EDITLINE
        // libedit se cae con un prompt o un texto que no sea del idioma puesto: siempre UTF-8.
        if (!setlocale(LC_CTYPE, "") || strcmp(nl_langinfo(CODESET), "UTF-8") != 0)
            g_utf8 = setlocale(LC_CTYPE, "C.UTF-8") != NULL;
        using_history();
        stifle_history(1000);
        rl_catch_signals = 0;      // Ctrl+C lo maneja al_interrumpir
        historia = historia_ruta();
        if (historia) historia_leer(historia);
#endif
    }

    char* entrada = NULL;
    size_t largo = 0;
    bool salir = false;
    // exit(code), también desde .load, cierra la shell.
    while (!salir && !kvm_exit_requested(s.vm, NULL)) {
        g_interrumpir = 0;
        char* linea = leer_linea(entrada != NULL);
        if (!linea) {
            if (g_tty) printf("\n");
            if (g_tty && g_interrumpir) {
                // Ctrl+C en el prompt: se descarta lo escrito y se empieza de nuevo.
                clearerr(stdin);
                free(entrada);
                entrada = NULL;
                largo = 0;
                continue;
            }
            break;
        }
        if (g_interrumpir) {
            // Ctrl+C en mitad de un bloque: se descarta.
            free(entrada);
            entrada = NULL;
            largo = 0;
        }
        if (!entrada) {
            if (!*linea) {
                free(linea);
                continue;
            }
            if (orden(&s, linea, &salir)) {
#ifdef KINTSUGI_EDITLINE
                if (g_tty) add_history(linea);
#endif
                free(linea);
                continue;
            }
        }
        size_t n = strlen(linea);
        char* nueva = realloc(entrada, largo + n + 2);
        if (!nueva) {
            free(linea);
            break;
        }
        entrada = nueva;
        memcpy(entrada + largo, linea, n);
        largo += n;
        entrada[largo++] = '\n';
        entrada[largo] = '\0';
        free(linea);
        if (abiertos(entrada) > 0) continue;   // falta cerrar algo

#ifdef KINTSUGI_EDITLINE
        if (g_tty) {
            char* para_historia = strndup(entrada, largo - 1);
            add_history(para_historia);
            free(para_historia);
        }
#endif
        ejecutar_codigo(&s, entrada);
        free(entrada);
        entrada = NULL;
        largo = 0;
    }
    free(entrada);

#ifdef KINTSUGI_EDITLINE
    if (historia) historia_guardar(historia);
#endif
    free(historia);
    int code = 0;
    kvm_exit_requested(s.vm, &code);
    freeBcStruct(s.vm->bytecode);   // el buffer es de la sesión (buffer_obj nulo)
    s.vm->bytecode = NULL;
    vm_runner_destroy(s.vm);
    dc_release(s.programa);
    dc_release(s.meta);
    return code;
}
