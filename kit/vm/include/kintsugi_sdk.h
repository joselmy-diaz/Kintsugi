/**
 * @file kintsugi_sdk.h
 * @brief Todo lo que necesita un plugin compilado fuera de Kintsugi.
 *
 *   find_package(Kintsugi CONFIG REQUIRED)
 *   kintsugi_add_plugin(mio mio.c)     # y mio.plugin al lado
 *
 * Guía: docs/vm/SDK.md. Solo estas cabeceras son públicas: las demás de
 * kit/vm/include cambian sin avisar.
 */
#ifndef KINTSUGI_SDK_H
#define KINTSUGI_SDK_H

#include "DataCore.h"             // KValue, arreglos, objetos y textos
#include "kintsugi_plugin_api.h"  // KFN_FUN, KFN_PLUGIN_NAME..., KContext y argumentos
#include "kintsugi_calls.h"       // llamar al programa y sus variables
#include "kintsugi_vm_api.h"      // información de la VM, exit, rutas
#include "waiter.h"               // esperas: funciones que se usan con await
#include "waiter_easy.h"          // macros para escribirlas con poco código
#include "vm_log.h"               // LOG_ERROR con el sitio del programa
#include "utils/num_cast.h"       // números a enteros sin sorpresas
#include "utils/base64.h"         // bytes a base64 y al revés

#endif // KINTSUGI_SDK_H
