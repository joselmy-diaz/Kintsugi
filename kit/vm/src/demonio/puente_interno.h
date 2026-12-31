#ifndef KINTSUGI_DEMONIO_PUENTE_INTERNO_H
#define KINTSUGI_DEMONIO_PUENTE_INTERNO_H

// Lo que comparten puente_scripts.c y puente_archivos.c: quién pide y si puede.
#include "interno.h"

typedef struct {
    char     nombre[KNOMBRE_MAX + 1];
    KPermiso permisos[KPERMISOS_MAX];
    size_t   n;
    KScript* script;
    KQuien*  quien;     // de la llamada que atiende (vale mientras dura), o NULL
} Copia;

/** false si esa VM no es un script del demonio. */
bool kpuente_copiar(struct VM* vm, Copia* c);
/** "remote.laptop", "script.home": quien empezó todo. */
void kpuente_persona(const Copia* c, char* out, size_t size);
/**
 * Lo administrativo: tiene que poder el script y, en una llamada, quien lo llama (y los de en
 * medio). `que` es para el mensaje: "to stop \"x\"". Si no, lo apunta en audit.log.
 */
bool kpuente_pueden(const Copia* c, const char* permiso, const char* objetivo, const char* que, char* err, size_t err_size);

/** daemon.files: {"ok":true,"value":...} o {"ok":false,"error":...} (malloc); NULL con err si no es un script. */
char* kpuente_archivos(struct VM* vm, const char* encargo, char* err, size_t err_size);

#endif
