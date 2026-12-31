// Lo que comparten fs.c y fs_manage.c (el plugin fs). No sale del plugin.
#ifndef KINTSUGI_FS_INTERNAL_H
#define KINTSUGI_FS_INTERNAL_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include "kintsugi_plugin_api.h"

#define FS_HIDDEN __attribute__((visibility("hidden")))

// La ruta que se abre: las relativas, desde la carpeta del script; "~/", la personal.
FS_HIDDEN const char* fs_resolver(KContext* ctx, const char* path, char* out, size_t size);

#define RUTA(var, path) char var##_buf[PATH_MAX]; const char* var = fs_resolver(ctx, path, var##_buf, sizeof var##_buf)

#endif
