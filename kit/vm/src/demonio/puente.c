// Puente entre el plugin `daemon` y el demonio (demonio/demonio.h): en
// `kintsugid` lleva sus funciones; en los demás procesos, nada.
#include "demonio/demonio.h"
#include <stdatomic.h>
#include <stdio.h>

static _Atomic(const KDemonioLocal*) local_registrado = NULL;

void kdemonio_registrar(const KDemonioLocal* local) {
    atomic_store(&local_registrado, local);
}

static const KDemonioLocal* local(void) {
    return atomic_load_explicit(&local_registrado, memory_order_acquire);
}

static int fuera(char* err, size_t err_size) {
    if (err && err_size) snprintf(err, err_size, "this VM is not a daemon script");
    return -1;
}

bool kdemonio_es_script(struct VM* vm) {
    const KDemonioLocal* l = local();
    return l && l->es_script(vm);
}

int kdemonio_local_leer(struct VM* vm, const char* clave, char** json, uint64_t* version,
                        char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    return l ? l->leer(vm, clave, json, version, err, err_size) : fuera(err, err_size);
}

int kdemonio_local_escribir(struct VM* vm, const char* clave, const char* json, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    return l ? l->escribir(vm, clave, json, err, err_size) : fuera(err, err_size);
}

int kdemonio_local_borrar(struct VM* vm, const char* clave, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    return l ? l->borrar(vm, clave, err, err_size) : fuera(err, err_size);
}

uint64_t kdemonio_version_clave(const char* clave) {
    const KDemonioLocal* l = local();
    return l ? l->version_clave(clave) : 0;
}

char* kdemonio_valor_clave(const char* clave) {
    const KDemonioLocal* l = local();
    return l ? l->valor_clave(clave) : NULL;
}

char* kdemonio_local_scripts(struct VM* vm, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->scripts(vm, err, err_size);
    fuera(err, err_size);
    return NULL;
}

char* kdemonio_local_registro(struct VM* vm, const char* nombre, size_t n, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->registro(vm, nombre, n, err, err_size);
    fuera(err, err_size);
    return NULL;
}

char* kdemonio_local_permisos(struct VM* vm, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->permisos(vm, err, err_size);
    fuera(err, err_size);
    return NULL;
}

int kdemonio_local_controlar(struct VM* vm, const char* orden, const char* nombre, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    return l ? l->controlar(vm, orden, nombre, err, err_size) : fuera(err, err_size);
}

char* kdemonio_local_quien(struct VM* vm) {
    const KDemonioLocal* l = local();
    return l ? l->quien(vm) : NULL;
}

int kdemonio_local_permitido(struct VM* vm, const char* permiso, const char* objetivo, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    return l ? l->permitido(vm, permiso, objetivo, err, err_size) : fuera(err, err_size);
}

char* kdemonio_local_archivos(struct VM* vm, const char* encargo, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->archivos(vm, encargo, err, err_size);
    fuera(err, err_size);
    return NULL;
}

char* kdemonio_local_modulos(struct VM* vm, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->modulos(vm, err, err_size);
    fuera(err, err_size);
    return NULL;
}

int kdemonio_local_modulo(struct VM* vm, const char* modulo, const char* variable, const char* funcion,
                          const char* args_json, char** json, char* codigo, size_t codigo_size,
                          char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->modulo(vm, modulo, variable, funcion, args_json, json, codigo, codigo_size, err, err_size);
    if (codigo && codigo_size) codigo[0] = '\0';
    return fuera(err, err_size);
}

char* kdemonio_local_sistema(struct VM* vm, const char* que, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->sistema(vm, que, err, err_size);
    fuera(err, err_size);
    return NULL;
}

char* kdemonio_local_pantalla(struct VM* vm, const char* op, const char* app, char* err, size_t err_size) {
    const KDemonioLocal* l = local();
    if (l) return l->pantalla(vm, op, app, err, err_size);
    fuera(err, err_size);
    return NULL;
}
