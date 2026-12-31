// Leer objetos pequeños (hasta DC_TREE_SMALL campos) directamente, sin pasar
// por dc_dict_get ni por la caché de campos: con un objeto nuevo en cada
// vuelta, rehacerla costaba más que mirar.
#ifndef KINTSUGI_SMALL_OBJECT_H
#define KINTSUGI_SMALL_OBJECT_H

#include "DataCore.h"
#include <string.h>

static inline DcTree* small_object(KValue v) {
    if (!kv_is_handle(v) || kv_handle_type(v) != TYPE_AVL_TREE) return NULL;
    DcTree* t = arena_get_unchecked(v);
    return t && !t->big ? t : NULL;
}

/** Un campo, o NULL si no está, si el objeto no es pequeño o si empieza por
 *  "_" (puede ser uno oculto, vm_hidden_field): entonces, por el camino de siempre. */
static inline KValue* small_field(KValue object, const char* key) {
    DcTree* t = small_object(object);
    if (!t || key[0] == '_') return NULL;
    for (uint32_t i = 0; i < t->size; i++)
        if (t->small[i].key[0] == key[0] && strcmp(t->small[i].key, key) == 0) return &t->small[i].value;
    return NULL;
}

/** Un closure tal como lo hace vm_make_closure: su función y lo que capturó. */
static inline bool closure_parts(KValue closure, KValue* function, KValue* env) {
    DcTree* t = small_object(closure);
    if (!t || t->size != 2 || strcmp(t->small[0].key, "__call") != 0 || strcmp(t->small[1].key, "__env") != 0) return false;
    *function = t->small[0].value;
    *env = t->small[1].value;
    return kv_type(*function) == TYPE_USER_FUNCTION;
}

#endif
