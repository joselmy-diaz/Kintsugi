"""Un módulo que arranca, para y recarga otros scripts y lee sus registros
(daemon.start, stop, reload, logs y permissions), solo con sus permisos; y las
mismas funciones desde un script sin instalar.

uso: control.py kintsugictl kintsugid kintsugi-installer
"""
import multiprocessing
import json, threading
from harness import main, until


# Quien llama también tiene que poder (administrador.md, regla 4).
CAN = " scripts.view - scripts.control *"


def call(daemon, module, function, *args, can=CAN):
    with daemon.connect() as c:
        c.ask(f"request modules.use {module}{can}")
        return c.ask(f"module_call {module} {function} {json.dumps(args)}")


def call_apart(*args, **options):
    """Lo mismo desde otro proceso: los permisos que pidió este duran mientras le quede una conexión sin cerrar."""
    context = multiprocessing.get_context("fork")
    answers = context.SimpleQueue()
    child = context.Process(target=lambda: answers.put(call(*args, **options)))
    child.start()
    child.join(30)
    return {} if answers.empty() else answers.get()


def run(daemon, checks, _):
    daemon.start()
    daemon.install("ticker", "plain_app", "boss", "rival")
    until(lambda: daemon.state_of("boss") == "serving" and daemon.state_of("rival") == "serving")
    act = lambda order, name, module="boss": call(daemon, module, "act", order, name).get("value")
    look = lambda *a, module="boss": call(daemon, module, "look", *a).get("value")
    becomes = lambda name, *states: until(lambda: daemon.state_of(name) in states)

    checks("stop", act("stop", "ticker") is True and becomes("ticker", "stopped"))
    checks("start", act("start", "ticker") is True and becomes("ticker", "running", "waiting"))
    checks("reload", act("reload", "ticker") is True and becomes("ticker", "running", "waiting"))
    checks("it says who asked", "stop ticker (requested by boss)" in str(look("logs", "daemon", 200)))
    lines = look("logs", "ticker", 5)
    checks("logs of a script", isinstance(lines, list) and 1 <= len(lines) <= 5 and "ticker" in str(lines), lines)
    checks("logs of the daemon", "ticker" in str(look("logs", "daemon", 100)))
    installed = look("permissions", "", 0)
    checks("permissions", {s["name"] for s in installed} == {"ticker", "plain_app", "boss", "rival"}, installed)

    refused = lambda why, function, *a, module="boss": why in str(call(daemon, module, function, *a).get("error"))
    checks("nor for who calls without it", "has no permission" in str(call_apart(daemon, "boss", "act", "stop", "ticker", can="").get("error"))
           and "has no permission" in str(call_apart(daemon, "boss", "look", "logs", "ticker", 5, can="").get("error"))
           and daemon.state_of("ticker") != "stopped")
    checks("no permission for that script", refused('rival has no permission to stop "ticker"', "act", "stop", "ticker", module="rival")
           and daemon.state_of("ticker") != "stopped")
    checks("no permission to look", refused("no permission to see", "look", "logs", "ticker", 5, module="rival")
           and refused("no permission to see", "look", "permissions", "", 0, module="rival"))
    checks("neither an app nor one that is not there", refused("is an app", "act", "start", "plain_app")
           and refused("no script named", "act", "stop", "missing") and refused("no installed script", "look", "logs", "missing", 5))
    checks("odd names", all(refused(why, "act", "stop", n) for n, why in
           (("", "invalid name"), ("a b", "invalid name"), ("a\nshutdown", "invalid name"), ("../boss", "invalid script name"),
            (7, "must be a string"), (None, "must be a string"))))

    # Siempre contesta antes de pararse.
    checks("a module reloads itself and answers first",
           all(act("reload", "boss") is True and until(lambda: act("start", "ticker")) for _ in range(20)))
    for _ in range(5):   # los dos a la vez: nadie se queda esperando
        both = [threading.Thread(target=act, args=("reload", b, a)) for a, b in (("boss", "rival"), ("rival", "boss"))]
        [t.start() for t in both]
        [t.join() for t in both]
        if not (becomes("boss", "serving") and becomes("rival", "serving")):
            break
    checks("two that reload each other do not get stuck", daemon.state_of("boss") == daemon.state_of("rival") == "serving")
    checks("a module stops itself", act("stop", "boss") is True and becomes("boss", "stopped"))

    daemon.write("outside.pz", '!# import "daemon"\n!# permission scripts.view\n!# permission scripts.control "ticker"\n'
                 'console.log(daemon.stop("ticker"), daemon.start("ticker"), daemon.logs("ticker", 3).length > 0, '
                 'daemon.permissions().length, daemon.stop("missing"));\n')
    code, out = daemon.run("outside.pz")
    checks("the same from a script that is not installed", code == 0 and "true true true 4 false" in out, out)


main("control", run)
