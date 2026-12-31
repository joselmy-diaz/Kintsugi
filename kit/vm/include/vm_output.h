#ifndef KINTSUGI_VM_OUTPUT_H
#define KINTSUGI_VM_OUTPUT_H

/**
 * Salida de los scripts y VM actual de cada hilo.
 *
 * Lo que un script imprime (console.log y compañía) pasa por vm_write. Sin
 * gancho va a stdout, como siempre; el demonio pone un gancho para guardar la
 * salida en el registro de cada script.
 *
 * vm_current() es la VM que ejecuta el hilo que llama (la pone el scheduler
 * alrededor de cada vm_step). Sirve para saber de qué script es un mensaje
 * del registro (LOG_ERROR) o una salida.
 */

#include <stdio.h>
#include <stddef.h>

struct VM;

typedef void (*VmOutputHook)(struct VM* vm, const char* text, size_t len, void* user);

/** Pone (o quita, con NULL) el gancho de salida. Llamar antes de arrancar las VMs. */
void vm_output_set_hook(VmOutputHook hook, void* user);
/** Escribe texto de un script: al gancho o a stdout. vm puede ser NULL (se usa vm_current()). */
void vm_write(struct VM* vm, const char* text, size_t len);

/** VM que ejecuta este hilo (NULL fuera de la VM). */
struct VM* vm_current(void);
void       vm_set_current(struct VM* vm);

/**
 * Captura para los plugins que imprimen con fprintf: vm_out_begin() abre un
 * FILE (stdout si no hay gancho, si no un búfer en memoria) y vm_out_end()
 * lo entrega con vm_write.
 */
typedef struct {
    FILE*  file;
    char*  buf;
    size_t len;
} VmOut;

void vm_out_begin(VmOut* out);
void vm_out_end(VmOut* out, struct VM* vm);

#endif /* KINTSUGI_VM_OUTPUT_H */
