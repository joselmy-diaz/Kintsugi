/**
 * @file main.c
 * @brief Plugin principal para Kintsugi VM
 * 
 * Funciones globales (sin prefijo de módulo): esperas (wait, check, result,
 * cancel, wait_for, open_file), reloj (now, time, date), number, type, to_json, from_json, env, args y exit.
 * Usa el sistema de auto-detección kfn_*
 * 
 * @author Kintsugi VM Team
 * @version 2.0
 * @date 2024-12-11
 */

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <time.h>
#include "kintsugi_plugin_api.h"
#include "kintsugi_vm_api.h"
#include "logging.h"
#include "utils/json.h"
#include "waiter_time.h"
#include "waiter_file.h"

// ============================================================================
// METADATOS DEL PLUGIN
// ============================================================================

KFN_PLUGIN_NAME("main");
KFN_PLUGIN_VERSION("2.0.0");
KFN_PLUGIN_DESC("Global functions: waits, clock, number, type, to_json, from_json, env, args and exit");

// Función de un argumento: declara su spec (para la firma) y lo parsea.
static Args* args_one(const char* name, ArgType type, KValue def) {
    Args* a = argsNew(1);
    argAdd(a, name, type, def);
    return a;
}

// ============================================================================
// wait(seconds) - Espera que termina pasados `seconds` (se lee con await)
// ============================================================================

KFN_ARGS(main_wait) { return args_one("seconds", ARG_NUM, kv_int(1)); }
KFN_DESC(main_wait) { return "Waiter that finishes after `seconds` (1 by default, with decimals); its result is those seconds. Read it with await"; }

KFN_FUN(main_wait) {
    (void)self;
    Args* a = kfn_main_wait_args();
    KValue w = KV_NULL;
    if (argsParse(a, args)) w = main_wait_start(kctx_vm(ctx), kv_to_number(argNamed(a, "seconds")));
    else LOG_ERROR("wait: %s", a->err);
    argsFree(a);
    return w;
}

// check(w), result(w) y cancel(w): un argumento, el waiter.
#define WAITER_FN(fname, desc, impl) \
    KFN_ARGS(main_##fname) { return args_one("waiter", ARG_ANY, KV_NULL); } \
    KFN_DESC(main_##fname) { return desc; } \
    KFN_FUN(main_##fname) { \
        (void)ctx; (void)self; \
        Args* a = kfn_main_##fname##_args(); \
        KValue r = KV_NULL; \
        if (argsParse(a, args)) r = impl(argNamed(a, "waiter")); \
        else LOG_ERROR(#fname ": %s", a->err); \
        argsFree(a); \
        return r; \
    }

WAITER_FN(check, "State of a waiter: \"pending\", \"done\" or \"cancelled\"", main_wait_status)
WAITER_FN(result, "Result of a finished waiter (null while it is pending)", main_wait_result)
WAITER_FN(cancel, "Cancel a pending waiter: true if it was cancelled, false if it had finished", main_wait_cancel)

// ============================================================================
// wait_for(w, timeout) - Espera bloqueando, sin gastar CPU
// ============================================================================

static Args* wait_for_args(void) {
    Args* a = argsNew(2);
    argAdd(a, "waiter", ARG_ANY, KV_NULL);
    argAdd(a, "timeout", ARG_NUM, kv_int(-1));
    return a;
}
KFN_ARGS(main_wait_for) { return wait_for_args(); }
KFN_DESC(main_wait_for) { return "Wait for a waiter blocking this VM (timeout in seconds; without it, no limit): its result, or null if it was cancelled or the time ran out"; }

KFN_FUN(main_wait_for) {
    (void)ctx; (void)self;
    Args* a = kfn_main_wait_for_args();
    KValue r = KV_NULL;
    if (argsParse(a, args)) r = main_wait_block(argNamed(a, "waiter"), kv_to_number(argNamed(a, "timeout")));
    else LOG_ERROR("wait_for: %s", a->err);
    argsFree(a);
    return r;
}

// ============================================================================
// open_file(path) - Lee un archivo sin bloquear la VM (se lee con await)
// ============================================================================

KFN_ARGS(main_open_file) { return args_one("path", ARG_STR, KV_NULL); }
KFN_DESC(main_open_file) { return "Read a file without blocking (a waiter: read it with await); its result is the text, or null if it cannot be read. Relative paths start at the folder of the script"; }

KFN_FUN(main_open_file) {
    (void)self;
    Args* a = kfn_main_open_file_args();
    KValue w = KV_NULL;
    if (!argsParse(a, args)) {
        LOG_ERROR("open_file: %s", a->err);
        argsFree(a);
        return KV_NULL;
    }
    struct VM* vm = kctx_vm(ctx);
    const char* path = dc_string_chars(argNamed(a, "path"));
    char full[PATH_MAX];
    if (kfn_outside_daemon(ctx, "open_file")) {   // como fs: sus permisos no cubren archivos
        if (*path && !kvm_path(vm, path, full, sizeof full)) LOG_ERROR("open_file: the path is too long");
        else w = main_open_file_start(vm, *path ? full : path);
    }
    argsFree(a);
    return w;
}


// ============================================================================
// now() - Segundos de CLOCK_MONOTONIC: el mismo reloj en todos los procesos
// (también en el demonio), como el de los fotogramas de una ventana.
// ============================================================================

KFN_DESC(main_now) { return "Seconds on a clock shared by every process (CLOCK_MONOTONIC)"; }

KFN_FUN(main_now) {
    (void)ctx; (void)self; (void)args;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return kv_double((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);
}

// ============================================================================
// number(x) - Texto a número ("12" -> 12, "1.5e3" -> 1500); null si no lo es
// ============================================================================

// Con -ffast-math isfinite() no sirve: se mira el exponente (todo unos es
// infinito o NaN).
static bool finite_number(double value) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof bits);
    return ((bits >> 52) & 0x7FF) != 0x7FF;
}

// El texto entero tiene que ser un número (con espacios alrededor): "12px"
// no lo es. Sin punto ni exponente y en rango, un entero.
static KValue parse_number(const char* text) {
    while (isspace((unsigned char)*text)) text++;
    if (!*text) return KV_NULL;
    bool decimal = strpbrk(text, ".eE") != NULL;
    char* end = NULL;
    errno = 0;
    if (!decimal) {
        long long whole = strtoll(text, &end, 10);
        if (end != text && errno == 0) {
            while (isspace((unsigned char)*end)) end++;
            if (!*end) return kv_int(whole);
        }
    }
    // Ni hexadecimal ni "inf"/"nan" (strtod los aceptaría).
    for (const char* p = text; *p && !isspace((unsigned char)*p); p++) {
        if (!(isdigit((unsigned char)*p) || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) {
            return KV_NULL;
        }
    }
    errno = 0;
    double value = strtod(text, &end);
    if (end == text || errno == ERANGE || !finite_number(value)) return KV_NULL;
    while (isspace((unsigned char)*end)) end++;
    return *end ? KV_NULL : kv_double(value);
}

KFN_ARGS(main_number) { return args_one("value", ARG_ANY, KV_NULL); }
KFN_DESC(main_number) { return "Number from a text (\"12\" -> 12, \" 1.5 \" -> 1.5); null if it is not a number. A number is returned as it is"; }

KFN_FUN(main_number) {
    (void)ctx; (void)self;
    KValue value = kfn_arg(args, 0);
    if (kv_is_number(value)) return value;
    if (dc_is_string(value)) return parse_number(dc_string_chars(value));
    return KV_NULL;
}

// ============================================================================
// time() y date(t, utc) - La hora del reloj (now() es monotónico)
// ============================================================================

KFN_DESC(main_time) { return "Seconds since 1970-01-01 UTC (wall clock, with decimals); for durations use now()"; }

KFN_FUN(main_time) {
    (void)ctx; (void)self; (void)args;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return kv_double((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);
}

KFN_ARGS(main_date) {
    Args* a = argsNew(2);
    argAdd(a, "time", ARG_ANY, KV_NULL);
    argAdd(a, "utc", ARG_ANY, KV_FALSE);
    return a;
}
KFN_DESC(main_date) {
    return "Parts of a time (time() if not given): {year, month 1-12, day, hour, minute, second, weekday 0-6 "
           "(0 is Sunday), yearday 1-366}; local time, or UTC with date(t, true)";
}

static void put_int(KValue dict, const char* key, int value) { dc_dict_put(dict, key, kv_int(value)); }

KFN_FUN(main_date) {
    (void)ctx; (void)self;
    KValue given = kfn_arg(args, 0);
    double seconds;
    if (kv_is_number(given)) {
        seconds = kv_to_number(given);
    } else if (kv_is_null(given)) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        seconds = (double)ts.tv_sec;
    } else {
        LOG_ERROR("date: the time must be a number of seconds (like time())");
        return KV_NULL;
    }
    if (!finite_number(seconds) || fabs(seconds) > 1e15) return KV_NULL;
    time_t t = (time_t)floor(seconds);
    struct tm parts;
    bool utc = kv_is_true(kfn_arg(args, 1));
    if (!(utc ? gmtime_r(&t, &parts) : localtime_r(&t, &parts))) return KV_NULL;
    KValue date = dc_tree_new();
    put_int(date, "year", parts.tm_year + 1900);
    put_int(date, "month", parts.tm_mon + 1);
    put_int(date, "day", parts.tm_mday);
    put_int(date, "hour", parts.tm_hour);
    put_int(date, "minute", parts.tm_min);
    put_int(date, "second", parts.tm_sec);
    put_int(date, "weekday", parts.tm_wday);
    put_int(date, "yearday", parts.tm_yday + 1);
    return date;
}

// ============================================================================
// exit(code) - Termina el script
// ============================================================================

KFN_ARGS(main_exit) { return args_one("code", ARG_NUM, kv_int(0)); }
KFN_DESC(main_exit) {
    return "End the script now with an exit code (0 by default): kintsugictl exits with it, a window "
           "closes and, in the daemon, only this script stops";
}

KFN_FUN(main_exit) {
    (void)self;
    Args* a = kfn_main_exit_args();
    if (!argsParse(a, args)) {
        LOG_ERROR("exit: %s", a->err);
        argsFree(a);
        return KV_NULL;
    }
    // El código del proceso es un byte (0-255), como en el shell.
    double code = kv_to_number(argNamed(a, "code"));
    argsFree(a);
    if (!finite_number(code) || code < 0 || code > 255) {
        LOG_ERROR("exit: the code must be a number from 0 to 255");
        code = 1;
    }
    kvm_exit(kctx_vm(ctx), (int)code);
    return KV_NULL;
}

// ============================================================================
// type(x) - Tipo de un valor
// ============================================================================

KFN_ARGS(main_type) { return args_one("value", ARG_ANY, KV_NULL); }
KFN_DESC(main_type) {
    return "Type of a value: \"null\", \"boolean\", \"number\", \"string\", \"array\", \"object\", "
           "\"function\" or \"waiter\"";
}

KFN_FUN(main_type) {
    (void)ctx; (void)self;
    return dc_string_new(kvm_value_type(kfn_arg(args, 0)));
}

// ============================================================================
// to_json(x) y from_json(texto) - JSON en una línea, como JSON.stringify y
// JSON.parse (las funciones y los waiters se escriben como null)
// ============================================================================

KFN_ARGS(main_to_json) { return args_one("value", ARG_ANY, KV_NULL); }
KFN_DESC(main_to_json) { return "The value as JSON text, on one line (like JSON.stringify)"; }

KFN_FUN(main_to_json) {
    (void)ctx; (void)self;
    JsonBuf b;
    json_buf_init(&b);
    json_write(&b, kfn_arg(args, 0));
    KValue text = dc_string_new(b.data ? b.data : "null");
    json_buf_free(&b);
    return text;
}

KFN_ARGS(main_from_json) { return args_one("text", ARG_STR, KV_NULL); }
KFN_DESC(main_from_json) { return "The value of a JSON text (like JSON.parse); null if it is not valid JSON"; }

KFN_FUN(main_from_json) {
    (void)ctx; (void)self;
    KValue text = kfn_arg(args, 0);
    if (!dc_is_string(text)) return KV_NULL;
    KValue v;
    char err[160];
    if (!json_parse(dc_string_chars(text), dc_string_len(text), &v, err, sizeof err)) {
        LOG_INFO("from_json: %s", err);
        return KV_NULL;
    }
    return v;
}

// ============================================================================
// env(name) - Variable de entorno
// ============================================================================

KFN_ARGS(main_env) { return args_one("name", ARG_STR, KV_NULL); }
KFN_DESC(main_env) { return "Value of an environment variable (env(\"HOME\")), or null if it is not set. Not in the daemon"; }

KFN_FUN(main_env) {
    (void)self;
    Args* a = kfn_main_env_args();
    if (!argsParse(a, args)) {
        LOG_ERROR("env: %s", a->err);
        argsFree(a);
        return KV_NULL;
    }
    // En el demonio sería el entorno de kintsugid (root), no el del usuario.
    KValue value = KV_NULL;
    if (kfn_outside_daemon(ctx, "env")) {
        const char* text = getenv(dc_string_chars(argNamed(a, "name")));
        if (text) value = dc_string_new(text);
    }
    argsFree(a);
    return value;
}

// ============================================================================
// args() - Argumentos del script (kintsugictl script.pz -- a b)
// ============================================================================

KFN_DESC(main_args) {
    return "Arguments given to the script: kintsugictl script.pz -- a b, or kintsugictl run APP a b, "
           "gives [\"a\", \"b\"] ([] if there are none)";
}

KFN_FUN(main_args) {
    (void)ctx; (void)self; (void)args;
    return kvm_script_args();
}
