// {{name}}: a plugin for Kintsugi. Each KFN_FUN({{name}}_x) is {{name}}.x in a script.
//
// A function gets its arguments in `args` (borrowed: do not release them) and
// returns a new reference, or KV_NULL.
#include "kintsugi_sdk.h"

KFN_PLUGIN_NAME("{{name}}");
KFN_PLUGIN_VERSION("0.1.0");
KFN_PLUGIN_DESC("What {{name}} does");

// {{name}}.greet(name): a function that answers at once.
KFN_ARGS({{name}}_greet) {
    Args* a = argsNew(1);
    argAdd(a, "name", ARG_STR, KV_NULL);
    return a;
}
KFN_DESC({{name}}_greet) { return "A greeting for name"; }
KFN_FUN({{name}}_greet) {
    (void)ctx; (void)self;
    const char* name = kfn_text(args, 0);
    if (!name) {
        LOG_ERROR("{{name}}.greet: the name must be a text");
        return KV_NULL;
    }
    char text[256];
    snprintf(text, sizeof text, "Hello, %s!", name);
    return dc_string_new(text);
}

// await {{name}}.later(seconds): a function that answers later, without
// stopping the program. `check` says if it is ready (it must not block) and
// `complete` makes the result; both run in the waiter thread.
BEGIN_WAITER_CONTEXT(Later)
    uint64_t when;
END_WAITER_CONTEXT(Later)

WAITER_CHECK(Later) { return waiter_now_ns() >= ctx->when; }
WAITER_COMPLETE(Later) { (void)ctx; return dc_string_new("done"); }
WAITER_DEFAULT_CLEANUP(Later)

KFN_ARGS({{name}}_later) {
    Args* a = argsNew(1);
    argAdd(a, "seconds", ARG_NUM, KV_NULL);
    return a;
}
KFN_DESC({{name}}_later) { return "\"done\" after some seconds (use it with await)"; }
KFN_FUN({{name}}_later) {
    (void)self;
    double seconds = kv_to_number(kfn_arg(args, 0));
    if (!(seconds >= 0 && seconds <= 3600)) {
        LOG_ERROR("{{name}}.later: seconds must be a number from 0 to 3600");
        return KV_NULL;
    }
    LaterContext* later = WAITER_NEW_CONTEXT(Later);
    if (!later) return KV_NULL;
    later->when = waiter_now_ns() + (uint64_t)(seconds * 1e9);
    WaiterSpec spec = WAITER_SPEC(Later, later, "{{name}}.later");
    spec.vm = kctx_vm(ctx);
    spec.deadline_ns = later->when;
    return waiter_start_spec(&spec);
}
