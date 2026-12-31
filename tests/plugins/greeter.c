// Plugin de prueba de tests/plugins/run.sh: da el módulo `greeter`, el marcado (y su
// comprobación, salvo con API_VERSION)
// y los documentos .greet. Se compila varias veces con otro GREETING, para ver
// cuál se ha cargado. Con GLOBAL da también una función global y con API_VERSION
// dice que es de otra versión del SDK.
#include "kintsugi_sdk.h"

#include <stdio.h>
#include <string.h>

#ifdef API_VERSION
KFN_EXPORT int kfn_plugin_api_version(void) { return API_VERSION; }
#else
KFN_PLUGIN_NAME("greeter");
#endif
KFN_PLUGIN_VERSION("1.0.0");
KFN_PLUGIN_DESC("Test plugin " GREETING);

KFN_DESC(greeter_hello) { return "Says which greeter this is"; }
KFN_FUN(greeter_hello) {
    (void)ctx; (void)self; (void)args;
    return dc_string_new(GREETING);
}

KFN_DESC(greeter_element) { return "The markup: gives the name of the tag"; }
KFN_FUN(greeter_element) {
    (void)ctx; (void)self;
    KValue tag = kfn_arg(args, 0);
    dc_retain(tag);
    return tag;
}

static KValue call_asked(KContext* ctx) {
    KValue function = vm_global_get(kctx_vm(ctx), "asked");
    return vm_is_callable(function) ? vm_call(kctx_vm(ctx), function, NULL, 0) : dc_string_new("nobody");
}

KFN_DESC(greeter_load) { return "Calls the function `asked` of the program, by its name"; }
KFN_FUN(greeter_load) {
    (void)args; (void)self;
    return call_asked(ctx);
}

KFN_DESC(greeter_page) { return "The same: by_name only with a literal text"; }
KFN_FUN(greeter_page) {
    (void)args; (void)self;
    return call_asked(ctx);
}

#ifdef GLOBAL
KFN_DESC(main_welcome) { return "A global function"; }
KFN_FUN(main_welcome) {
    (void)ctx; (void)self; (void)args;
    return dc_string_new("welcome");
}
#endif

KFN_PLUGIN_OPEN(path, options) {
    const char* name = strrchr(path, '/');
    KValue theme = dc_dict_get(options, "theme"), frames = dc_dict_get(options, "frames");
    printf("%s opens %s, theme %s, frames %d, check %d\n", GREETING, name + 1,
           dc_is_string(theme) ? dc_string_chars(theme) : "-", kv_is_number(frames) ? (int)kv_to_number(frames) : 0,
           kv_is_true(dc_dict_get(options, "check")));
    return kv_is_true(dc_dict_get(options, "check")) ? 3 : 0;
}

#if !defined(API_VERSION) && !defined(GLOBAL)
// Dice lo que recibe de cada elemento: "row: gap=8 size=? ... (text)".
static void tell(KValue element, KPluginMarkupReport report, void* data) {
    char line[512];
    const char* tag = dc_string_chars(dc_dict_get(element, "tag"));
    int n = snprintf(line, sizeof line, "%s:", tag);
    KValue attributes = dc_dict_get(element, "attributes"), children = dc_dict_get(element, "children");
    for (uint32_t i = 0; i < dc_array_len(attributes); i++) {
        KValue one = dc_array_get(attributes, i), value = dc_dict_get(one, "value");
        const char* name = kv_is_true(dc_dict_get(one, "spread")) ? "..." : dc_string_chars(dc_dict_get(one, "name"));
        n += snprintf(line + n, sizeof line - (size_t)n, " %s", name);
        if (kv_is_true(dc_dict_get(one, "unknown"))) n += snprintf(line + n, sizeof line - (size_t)n, "=?");
        else if (dc_is_string(value)) n += snprintf(line + n, sizeof line - (size_t)n, "=%s", dc_string_chars(value));
        else if (kv_is_number(value)) n += snprintf(line + n, sizeof line - (size_t)n, "=%g", kv_to_number(value));
        else if (kv_is_true(value)) n += snprintf(line + n, sizeof line - (size_t)n, "=yes");
    }
    for (uint32_t i = 0; i < dc_array_len(children); i++) {
        KValue child = dc_array_get(children, i);
        n += snprintf(line + n, sizeof line - (size_t)n, " (%s)", dc_string_chars(dc_is_string(child) ? child : dc_dict_get(child, "tag")));
    }
    if (strcmp(tag, "fine") != 0) report(data, element, line);
    for (uint32_t i = 0; i < dc_array_len(children); i++)
        if (dc_is_dict(dc_array_get(children, i))) tell(dc_array_get(children, i), report, data);
}
KFN_PLUGIN_CHECK_MARKUP(element, report, data) { tell(element, report, data); }
#endif
