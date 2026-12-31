// El código de las etiquetas (<text>...</text>): la gramática y lo que se emite,
// en parsers/markup.yinc.
#include "compiler.h"
#include "Modules.h"
#include "plugin_info.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool markup_is_component(const char* tag) {
    return isupper((unsigned char)tag[0]) || tag[0] == '$' || strchr(tag, '.') != NULL;
}

// bind={name}, bind={form.name}: se pasa el nombre de la variable (el plugin la
// lee y la cambia). Un campo de una local (bind={task.done} dentro de un
// map) no tiene un nombre que buscar: se pasa el objeto y el campo.
void emitBindPath(Compiler* c, const char* name) {
    KValue path = dottedPath(name);
    uint32_t n = dc_array_len(path);
    const char* first = dc_string_chars(dc_array_get(path, 0));
    if (n > 1 && resolveName(c, first) != -1) {
        KValue owner = dc_array_new(n - 1);
        for (uint32_t i = 0; i + 1 < n; i++) dc_array_push(owner, dc_array_get(path, i));
        emitPushText(c, "object");
        emitLoadPath(c, owner);
        dc_release(owner);
        emitPushText(c, "field");
        emitPushValue(c->bc, dc_array_get(path, n - 1));
        emitMakeObject(c->bc, 2);
    } else if (n == 1 && resolveName(c, first) != -1) {
        // Se busca por su nombre al dibujar, y entonces una local ya no existe.
        char message[256];
        snprintf(message, sizeof message, "bind needs a global variable or a field of an object: '%s' is a local variable\n"
                 "   Keep it in an object and use a field: bind={form.%s}\n", first, first);
        piece_error(c, message);
        emitPushText(c, name);
    } else {
        noteUse(c, first);
        emitPushText(c, name);
    }
    dc_release(path);
}

// --- El orden de los atributos ---
// Un arreglo por elemento abierto, con textos cuya primera letra dice qué
// son: w nombres seguidos, k un class escrito, c la temporal de un
// class={...}, s la temporal de un {...objeto}.

void markup_reset(Compiler* c) {
    dc_release(c->markup_orders);
    c->markup_orders = KV_NULL;
}

static void markup_order_begin(Compiler* c) {
    if (!dc_is_array(c->markup_orders)) c->markup_orders = dc_array_new(4);
    KValue items = dc_array_new(4);
    dc_array_push(c->markup_orders, items);
    dc_release(items);
}

void markup_order_add(Compiler* c, char kind, const char* text) {
    KValue items = dc_array_get(c->markup_orders, -1);
    KValue last = dc_array_len(items) ? dc_array_get(items, -1) : KV_NULL;
    bool join = kind == 'w' && dc_is_string(last) && dc_string_chars(last)[0] == 'w';
    size_t size = (join ? strlen(dc_string_chars(last)) : 1) + strlen(text) + 2;
    char* joined = malloc(size);
    if (!joined) { piece_error(c, "out of memory"); return; }
    if (join) snprintf(joined, size, "%s %s", dc_string_chars(last), text);
    else snprintf(joined, size, "%c%s", kind, text);
    KValue item = dc_string_new(joined);
    free(joined);
    if (join) dc_array_set(items, -1, item);
    else dc_array_push(items, item);
    dc_release(item);
}

// class={expr}, con su valor en la pila: se guarda para el orden.
void markup_order_class(Compiler* c) {
    Temporary value = emitStoreTemporary(c);
    emitLoadName(c, value.name);
    markup_order_add(c, 'c', value.name);
}

// Tras los hijos: el cuarto argumento, si hace falta, y la llamada.
void markup_element_call(Compiler* c) {
    KValue items = dc_array_pop(c->markup_orders);
    uint32_t n = dc_array_len(items);
    bool spread = false, several = false;
    for (uint32_t i = 0; i < n; i++) {
        const char* item = dc_string_chars(dc_array_get(items, i));
        spread |= item[0] == 's';
        several |= item[0] == 'w' && strchr(item, ' ') != NULL;
    }
    // Sin {...}, un class parte los nombres en dos tramos: se juntan.
    if (!spread && n > 1) {
        size_t size = 1;
        for (uint32_t i = 0; i < n; i++) size += strlen(dc_string_chars(dc_array_get(items, i))) + 1;
        char* names = calloc(1, size);
        if (!names) { piece_error(c, "out of memory"); dc_release(items); return; }
        for (uint32_t i = 0; i < n; i++) {
            const char* item = dc_string_chars(dc_array_get(items, i));
            if (item[0] != 'w') continue;
            if (names[0]) strcat(names, " ");
            strcat(names, item + 1);
        }
        several = strchr(names, ' ') != NULL;
        if (several) emitPushText(c, names);
        free(names);
    } else if (!spread && several) {
        emitPushText(c, dc_string_chars(dc_array_get(items, 0)) + 1);
    } else if (spread) {
        if (n > 255) piece_error(c, "too many attributes in an element");
        for (uint32_t i = 0; i < n; i++) {
            const char* item = dc_string_chars(dc_array_get(items, i));
            if (item[0] == 'w') {
                emitPushText(c, item + 1);
            } else if (item[0] == 's') {
                emitLoadName(c, item + 1);
            } else {
                if (item[0] == 'k') emitPushText(c, item + 1);
                else emitLoadName(c, item + 1);
                emitMakeArray(c->bc, 1);
            }
        }
        emitMakeArray(c->bc, (uint8_t)n);
    }
    dc_release(items);
    emitOpArg(c->bc, spread || several ? 4 : 3);
}

// La función `element` del plugin y la etiqueta: su nombre, o su componente.
void markupOpen(Compiler* c, KValue token) {
    markup_order_begin(c);
    const char* tag = token_text(token);
    const char* module = modules_markup();
    if (!module) {
        token_report(token, TOKEN_REPORT_ERROR, "no plugin installed gives the markup <%s> (\"markup yes\" in its .plugin)\n", shownName(tag));
        c->failed = true;
        module = "markup";
    }
    char element[PLUGIN_NAME_SIZE + sizeof ".element"];
    snprintf(element, sizeof element, "%s.element", module);
    KValue path = dottedPath(element);
    emitOpValue(c->bc, OP_LOAD_VAR, path);
    dc_release(path);
    if (!markup_is_component(tag)) {
        emitPushValue(c->bc, token_value(token));
        return;
    }
    path = dottedPath(tag);
    emitLoadPath(c, path);   // un componente puede ser una local
    dc_release(path);
}

bool markupAttrName(Compiler* c, KValue name) {
    emitPushValue(c->bc, token_value(name));
    markup_order_add(c, 'w', token_text(name));
    return strcmp(token_text(name), "class") == 0;
}

void markupSpread(Compiler* c) {
    Temporary object = emitStoreTemporary(c);
    markup_order_add(c, 's', object.name);
    emitLoadName(c, object.name);
    emitMergeFields(c);
}
