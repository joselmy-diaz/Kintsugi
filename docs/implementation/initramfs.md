# La VM en el initramfs: pantalla de carga y descifrado del disco

Plan para que una interfaz de Trama, ejecutada por la VM, se vea desde el
arranque (dentro del initramfs) y pida la contraseña del disco cifrado.
Nada de esto está hecho todavía.

## Punto de partida (esta máquina)

- Initramfs con **dracut**, sin systemd (`omit_dracutmodules+=" systemd-initrd ..."`),
  `hostonly`, comprimido con zstd: 38 MB (`/boot/initramfs-linux.img`).
- Disco: `nvme0n1p2` LUKS → LVM `vg0` → `root` (btrfs) y `home` (ext4).
  La línea del kernel trae `rd.luks.uuid=...` y `root=/dev/mapper/vg0-root`.
- El arranque lo lleva **Limine** (`/boot/limine.conf`).
- Ya hay un módulo propio, `90fb-cuadrado`: un binario estático que dibuja
  una animación en `/dev/fb0` desde un hook `pre-udev`.
- La contraseña la pide `70crypt` (`cryptroot-ask.sh` → `ask_for_password`
  en `70crypt-lib/crypt-lib.sh`). **Si Plymouth está y responde a
  `plymouth --ping`, la pide con `plymouth ask-for-password --command=...`;
  si no, por la consola.** Es el único sitio de dracut que usa Plymouth.
- Pantalla: `/dev/dri/card1` (i915) y `/dev/fb0`. Antes de que cargue i915
  existe `simpledrm` (módulo `45simpledrm`), con el framebuffer de EFI.

## Lo que impide hacerlo hoy

1. **Dependencias**: `libtrama.so` arrastra FFmpeg (≈150 bibliotecas) y
   SDL2. Con KMS/DRM, SDL además necesita GBM/EGL (Mesa: decenas de MB).
   ThorVG ya dibuja en la CPU, así que no hace falta GPU para nada.
2. **Teclado**: SDL con evdev traduce las teclas con su propio mapa. Para
   una contraseña tiene que valer la distribución del usuario (la que
   dracut carga con `i18n` y `loadkeys`).
3. **La contraseña** terminaría en un texto de la VM (`bind={clave}`):
   en el heap, sin borrar y visible para todo el script.
4. **Un fallo deja la máquina sin arrancar.** Todo tiene que poder fallar
   y volver al método de siempre.

## Diseño

```
initramfs
├── kintsugiVm + libkintsugi_vm + plugins mínimos (sin compilador: se lleva el .kbc)
├── libtrama (compilación "boot": sin SDL ni FFmpeg; dibuja en DRM o fbdev)
├── boot.kbc            el script de la pantalla (compilado al generar el initramfs)
├── theme.conf, fuente  el tema del usuario se copia al generar
└── /usr/bin/plymouth   intermediario: habla con la VM por un socket
```

La pieza clave es el **intermediario `plymouth`**: dracut sigue haciendo
todo lo suyo (varios discos, reintentos, `rd.luks.*`, keyfiles, LVM) y solo
cambia quién pide la contraseña:

```
cryptroot-ask ─► plymouth --ping                 ─► ¿está la VM? (socket)
              └► plymouth ask-for-password
                   --prompt "..." --number-of-tries=N --command="cryptsetup luksOpen ..."
                     │  pide la contraseña a la VM (la pantalla la muestra)
                     │  la pasa por stdin a --command y devuelve su resultado
                     └► si falla, "contraseña incorrecta" en la pantalla y otra vez
```

Si la VM no arrancó, murió o no contesta a tiempo, `--ping` falla y dracut
pide la contraseña por la consola, como hoy. No hay que tocar dracut ni
saltarse su módulo `crypt`.

## Fases

### Fase 0: red de seguridad (antes de tocar el arranque)

- **Todo se prueba primero en QEMU** (`qemu-system-x86_64` ya está
  instalado), nunca primero en esta máquina.
- `tests/initramfs/run_qemu.sh`:
  - genera un initramfs de prueba en `out/` (`dracut --no-hostonly --conf ... out/initramfs-test.img`, sin tocar `/boot`);
  - crea un disco LUKS en un archivo (`cryptsetup luksFormat` sobre un archivo no necesita root);
  - arranca `/boot/vmlinuz-linux` con ese initramfs;
  - escribe la contraseña con QMP `sendkey` y toma capturas con `screendump`;
  - comprueba por la consola serie que aparece `/dev/mapper/luks-*`, con un hook que imprime una marca.

  Es una prueba de ctest con la etiqueta `initramfs`, opcional (solo si hay
  QEMU).
- Escape: `rd.kintsugi=0` en la línea del kernel desactiva todo (se edita
  desde el menú de Limine).
- Al instalarlo de verdad: una entrada extra en `limine.conf` con el
  initramfs de antes (`initramfs-linux-fallback.img`), para poder volver.
  Instalarlo en el sistema solo se hará si se pide.

### Fase 1: Trama sin SDL (salida "boot")

- Una interfaz de salida en Trama (es el primer paso del plan de niveles:
  `TramaBackend`, con dibujar, medir texto y cargar imágenes):
  - `backend_drm.c`: libdrm, *dumb buffer*, modeset del conector activo y copia del lienzo ARGB de ThorVG. Sin GBM ni EGL.
  - `backend_fbdev.c`: `/dev/fb0`, por si no hay DRM.
  - Cambio de dispositivo: `simpledrm` (card0) desaparece cuando carga i915 (card1). Al ver `ENODEV`, se vuelve a abrir el nuevo y se redibuja. Así la pantalla puede salir antes de que cargue i915.
- **Teclado desde la TTY** (`/dev/tty1` en modo raw): el kernel ya aplica
  la distribución que cargó dracut, así que `ñ`, `@`... salen bien sin
  libxkbcommon. Con `KD_GRAPHICS` la consola de texto no pinta encima; al
  salir se restaura (también si la VM muere: lo restaura el intermediario o
  el hook).
- CMake: un preset `initramfs`:
  - `TRAMA_WITH_VIDEO=OFF`, sin SDL, sin libedit, sin dbus, sin SSL;
  - plugins mínimos (`main`, `console`, `trama`, `boot`), sin `ffi`, `fs` ni `daemon`;
  - objetivo: **menos de 4 MB añadidos** al initramfs (la fuente incluida). Se mide con `lsinitrd`.

### Fase 2: contraseñas que el script no ve

- `<input bind={clave} password>`: dibuja `•`. El texto no va a una
  variable de la VM: Trama lo guarda en un búfer propio (`mlock`, se borra
  con `explicit_bzero`) y el script solo recibe un objeto opaco
  (`{__secret: n}`) que puede pasar a `boot.unlock` o borrar. Sirve
  también fuera del arranque (formularios con contraseña).
- Ni el inspector, ni `trama.markup`, ni los registros muestran su valor.

### Fase 3: plugin `boot`

Solo en el initramfs (se niega a cargar si `/` no es el del initramfs):

| Función | Qué hace |
|---|---|
| `boot.request()` | La petición pendiente del intermediario: `{prompt, tries}` o `null` |
| `boot.answer(secret)` | Contesta con la contraseña; devuelve `true`/`false` cuando `cryptsetup` termina |
| `boot.cmdline(name)` | Un argumento del kernel (`rd.luks.uuid`, `quiet`...) |
| `boot.stage()` | En qué punto va el arranque (`udev`, `unlock`, `mount`, `switch-root`), para la barra de progreso |
| `boot.message()` | Mensajes de dracut (avisos y errores) para mostrarlos |

- El socket es `/run/kintsugi-boot.sock`, con permisos 0600 (en el
  initramfs todo es root).
- La contraseña viaja del búfer de Trama al socket y de ahí a la entrada
  estándar de `cryptsetup`. Nunca está en un archivo ni en la línea de
  órdenes.
- Alternativa más adelante: abrir con `libcryptsetup`
  (`crypt_activate_by_passphrase`) sin el intermediario. Por ahora no, para
  no reimplementar lo que dracut ya hace bien.

### Fase 4: el intermediario `plymouth`

Un programa pequeño en C, estático: `kit/boot/plymouth_shim.c`, o donde
encaje.

- `--ping`: 0 si el socket de la VM responde en menos de 200 ms.
- `ask-for-password --prompt P --number-of-tries N --command C`: pide la contraseña a la VM, ejecuta `C` con ella en la entrada estándar y repite hasta N veces. Si la VM deja de responder a mitad, la pide él mismo por la consola.
- `quit`, `--newroot`, `display-message`, `message`, `update` y cualquier otra orden: se pasan a la VM si está, y siempre devuelven 0. Una orden desconocida no puede romper el arranque.

### Fase 5: módulo de dracut `95kintsugi`

En el repositorio, en `integracion/dracut/95kintsugi/` (no es un ejemplo ni
parte de `kit/`):

- `module-setup.sh`:
  - `check` exige `kintsugiVm` y `boot.kbc`;
  - `depends` necesita `crypt`, `drm` y `i18n`;
  - `install` instala los binarios, los plugins, la fuente, el tema del usuario (`~/.config/trama/theme.conf` de quien genera, o `/etc/kintsugi/boot-theme.conf`) y el intermediario como `/usr/bin/plymouth`;
  - no debe convivir con `45plymouth`: si está, avisa y no instala el intermediario.
- Hooks:
  - `pre-trigger`: arranca la VM en segundo plano con el script, salvo con `rd.kintsugi=0`. La VM espera a que aparezca `/dev/dri/card*` o `/dev/fb0`;
  - `pre-pivot`: `plymouth quit`. La VM suelta DRM y la TTY y sale; el último frame queda en pantalla hasta que lo cambie el sistema;
  - `emergency`: igual que `pre-pivot`, para que la consola de rescate se vea.
- Sustituye a `90fb-cuadrado` (o lo desactiva cuando está `95kintsugi`):
  su animación se rehace como script de Trama.
- `kintsugictl boot build [script.pt]` compila el script a `.kbc` y llama a
  `dracut` (con confirmación; necesita root).

### Fase 6: la pantalla

`examples/arranque/boot.pt`, el script por defecto:

- Logo y animación mientras udev carga y espera el disco.
- Al llegar la petición: un campo `password`, el aviso de mayúsculas, el intento (`1/3`) y "contraseña incorrecta".
- Después: una barra o indicador hasta `pre-pivot`.
- Usa el tema del usuario (Fase 1 del trabajo de temas), con un tema claro u oscuro según el preset.

### Fase 7: medir y endurecer

- Tiempos (`rd.debug` y marcas en la consola serie):
  - hasta el primer frame, con el objetivo de menos de 300 ms desde que hay DRM;
  - el arranque completo antes y después, en las mismas condiciones.
- Si se cuelga: un *watchdog* en el intermediario. Si la VM no dibuja nada
  en 5 s, se pasa a la consola.
- `rd.kintsugi.debug` guarda el registro de la VM en `/run/initramfs/kintsugi.log`.
- Pruebas: QEMU con contraseña buena, mala, tres veces mala, sin DRM (solo
  fbdev), con `rd.kintsugi=0` y con la VM muerta a mitad. Las seis deben
  terminar con el disco abierto o en la consola de dracut, nunca colgadas.

## Seguridad

- El initramfs está en `/boot`, que no está cifrado. Quien tenga acceso
  físico ya puede cambiarlo hoy (*evil maid*); esto no lo empeora, pero
  tampoco lo arregla. Para eso harían falta Secure Boot con una imagen
  firmada (UKI) o medir el arranque con el TPM, como trabajo aparte.
- Solo se ejecuta bytecode metido en la imagen al generarla, nunca archivos
  del disco.
- Sin `ffi`, sin `fs` de escritura, sin red y sin el demonio.
- La contraseña:
  - vive solo en el búfer de Trama y en la tubería hacia `cryptsetup`;
  - no aparece en los argumentos, el entorno ni los registros;
  - se borra en cuanto `cryptsetup` termina.

## Orden propuesto

0 → 1 → 2 → 4 → 3 → 5 → 6 → 7. El intermediario (4) va antes del plugin
(3) porque ya se puede probar en QEMU con un script mínimo que conteste
siempre lo mismo. Hasta la Fase 5 no se toca `/boot`, y solo si se pide.

## Decisiones pendientes

- ¿Sustituir `90fb-cuadrado` o dejar su animación hasta que esté la de
  Trama?
- ¿Solo teclado, o también el touchpad para elegir opciones (por ejemplo,
  "arrancar en modo rescate")? El touchpad necesitaría evdev además de la TTY.
- ¿Más adelante, desbloqueo con TPM o llave FIDO2 desde la misma pantalla?
