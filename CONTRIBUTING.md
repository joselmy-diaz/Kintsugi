# Guía de Contribución a Kintsugi

¡Gracias por tu interés en contribuir al proyecto Kintsugi! Esta guía te ayudará a comenzar.

## 📋 Tabla de Contenidos

- [Código de Conducta](#código-de-conducta)
- [Cómo Contribuir](#cómo-contribuir)
- [Configuración del Entorno de Desarrollo](#configuración-del-entorno-de-desarrollo)
- [Estándares de Código](#estándares-de-código)
- [Proceso de Pull Request](#proceso-de-pull-request)
- [Reportar Bugs](#reportar-bugs)
- [Sugerir Mejoras](#sugerir-mejoras)

## Código de Conducta

Este proyecto sigue un código de conducta profesional. Se espera que todos los contribuyentes:
- Sean respetuosos y constructivos
- Acepten críticas constructivas
- Se enfoquen en lo mejor para la comunidad
- Muestren empatía hacia otros miembros

## Cómo Contribuir

### 1. Fork del Repositorio

```bash
# Haz fork en GitHub, luego clona tu fork
git clone --recursive https://github.com/TU_USUARIO/Kintsugi.git
cd Kintsugi
```

### 2. Crear una Rama

```bash
git checkout -b feature/mi-nueva-caracteristica
# o
git checkout -b fix/correccion-de-bug
```

### 3. Realizar Cambios

Haz tus cambios siguiendo los [estándares de código](#estándares-de-código).

### 4. Commit

```bash
git add .
git commit -m "Descripción clara del cambio"
```

### 5. Push y Pull Request

```bash
git push origin feature/mi-nueva-caracteristica
```

Luego crea un Pull Request en GitHub.

## Configuración del Entorno de Desarrollo

### Prerrequisitos

- CMake 3.21+ y Ninja
- Clang o GCC con C23
- Lemon
- OpenSSL 3.5+
- Git
- Opcional: libedit, libffi, dbus y Python 3 (para las pruebas)

### Instalación en Debian 13

Ubuntu 24.04 trae OpenSSL 3.0 y no vale.

```bash
sudo apt update
sudo apt install cmake ninja-build clang lemon git pkg-config python3 \
    libssl-dev libedit-dev libffi-dev libdbus-1-dev
```

### Compilación

```bash
# Clonar con submódulos
git clone --recursive https://github.com/joselmy-diaz/Kintsugi.git
cd Kintsugi

# Compilar
cmake --preset release && cmake --build --preset release
```

### Ejecutar Tests

Cada biblioteca tiene sus pruebas al lado (`kit/vm/tests`,
las de DataCore en su submódulo y las de Trama y Karakuri en sus proyectos). Las que necesitan la VM,
el cliente o varios módulos están en `tests/`. Todas se ejecutan con `ctest`:

```bash
cmake --preset debug-asan && cmake --build --preset debug-asan
ctest --preset debug-asan          # o debug-tsan para ThreadSanitizer
```

## Estándares de Código

### Estilo de Código C

- **Indentación**: 4 espacios (no tabs)
- **Llaves**: Estilo K&R
  ```c
  if (condicion) {
      // código
  } else {
      // código
  }
  ```
- **Nombres**: 
  - Funciones: `camelCase` o `snake_case` (consistente con el componente)
  - Variables: `snake_case`
  - Constantes: `UPPER_CASE`
  - Tipos: `PascalCase`

### Comentarios

- Usar comentarios Doxygen para funciones públicas:
  ```c
  /**
   * @brief Descripción breve
   * 
   * Descripción detallada de la función.
   * 
   * @param param1 Descripción del parámetro
   * @return Descripción del valor de retorno
   */
  ```

- Comentarios inline para lógica compleja:
  ```c
  // Verificar si el buffer tiene suficiente espacio
  if (buffer->size - buffer->position < required) {
      // Expandir buffer...
  }
  ```

### Seguridad

- ❌ NO usar funciones inseguras: `strcpy`, `sprintf`, `gets`
- ✅ Usar alternativas seguras: `strncpy`, `snprintf`, `fgets`
- ✅ Siempre validar entradas
- ✅ Verificar valores de retorno
- ✅ Liberar memoria asignada

### Ejemplo de Código Bueno

```c
/**
 * @brief Copia una cadena de forma segura
 * 
 * @param dest Buffer de destino
 * @param src Cadena fuente
 * @param size Tamaño del buffer de destino
 * @return true si éxito, false si error
 */
bool safe_string_copy(char* dest, const char* src, size_t size) {
    if (!dest || !src || size == 0) {
        return false;
    }
    
    strncpy(dest, src, size - 1);
    dest[size - 1] = '\0';
    return true;
}
```

## Proceso de Pull Request

### Checklist Antes de Enviar

- [ ] El código compila sin errores
- [ ] Se han ejecutado los tests existentes
- [ ] Se han añadido tests para nueva funcionalidad
- [ ] La documentación está actualizada
- [ ] Los commits tienen mensajes descriptivos
- [ ] El código sigue los estándares del proyecto
- [ ] No hay warnings de compilación

### Formato del Pull Request

**Título**: Descripción breve del cambio

**Descripción**:
```
## Qué cambia este PR

Descripción detallada de los cambios

## Por qué

Razón del cambio (bug fix, nueva característica, mejora)

## Cómo se probó

Descripción de cómo se probaron los cambios

## Checklist

- [ ] Tests añadidos/actualizados
- [ ] Documentación actualizada
- [ ] Sin warnings de compilación
```

### Revisión de Código

- Los mantenedores revisarán tu PR
- Pueden solicitar cambios
- Una vez aprobado, será fusionado

## Reportar Bugs

### Información Necesaria

Al reportar un bug, incluye:

1. **Descripción**: Qué está pasando vs. qué debería pasar
2. **Pasos para reproducir**:
   ```
   1. Compilar con...
   2. Ejecutar...
   3. Ver error...
   ```
3. **Entorno**:
   - OS: Debian 13
   - Compiler: Clang 19
   - CMake: 3.31
4. **Logs/Output**: Copia del error
5. **Código relevante**: Si aplica

### Template de Issue

```markdown
**Describe el bug**
Una descripción clara del problema.

**Para Reproducir**
Pasos para reproducir:
1. ...
2. ...

**Comportamiento Esperado**
Qué debería pasar.

**Screenshots/Logs**
Si aplica, añade capturas o logs.

**Entorno:**
 - OS: [ej. Debian 13]
 - Compilador: [ej. Clang 19]
 - Versión: [ej. commit hash]
```

## Sugerir Mejoras

### Características Nuevas

Antes de implementar una característica grande:

1. **Abre un Issue** para discutir la idea
2. **Espera feedback** de los mantenedores
3. **Diseña** la solución
4. **Implementa** siguiendo los estándares

### Áreas de Contribución

Áreas donde las contribuciones son especialmente bienvenidas:

- 🐛 **Bug Fixes**: Corrección de errores
- 📝 **Documentación**: Mejoras a README, comentarios, guías
- 🧪 **Tests**: Añadir o mejorar tests
- ⚡ **Performance**: Optimizaciones
- 🔒 **Seguridad**: Correcciones de seguridad
- ✨ **Features**: Nuevas características (previa discusión)

## Estructura del Proyecto

```
Kintsugi/
├── Interpreter/      # Escáner, parser Lemon y compilador
├── ctl/              # kintsugictl: el lanzador en C y la shell (src/, include/), ctl.pz, daemon.pz (órdenes del demonio) y la plantilla de init (van dentro de kintsugictl)
├── lib/              # Biblioteca de Kintsugi en .pz
├── kit/
│   ├── DataCore/     # Valores y estructuras de datos (submódulo)
│   └── vm/           # Máquina virtual y SDK para plugins (docs/vm/SDK.md)
├── examples/         # Ejemplos
├── tests/            # Pruebas de integración (VM, cliente y varios módulos)
└── docs/             # Documentación
```

Cada componente tiene su propio README con detalles específicos.

## Preguntas

Si tienes preguntas, puedes:
- Abrir un Issue con la etiqueta `question`
- Revisar Issues existentes
- Leer la documentación en los README de cada componente

## Licencia

El proyecto usa la [PolyForm Noncommercial 1.0.0](LICENSE) y se vende una [licencia comercial](COMMERCIAL-LICENSE.md) a
las empresas. Al contribuir, aceptas que tu código se publique con la primera y que Joselmy Díaz pueda incluirlo también
en la segunda. Lo que escribiste sigue siendo tuyo.

---

¡Gracias por contribuir a Kintsugi! 🙏

## Reglas de portabilidad de `KValue` (DataCore)

DataCore se compila con uno de dos modelos de valores (`KINTSUGI_VALUE_MODEL`:
`KV64` por defecto, `ID32` compacto). Todo el código, en los dos modos, cumple
estas reglas (`ID32` está sin hacer: `docs/implementation/pendiente.md`):

1. Nadie lee `.bits` ni supone `sizeof(KValue) == 8` fuera de
   `kvalue_kv64.h` y `kvalue_id32.h`. El test `check_bits` (ctest) falla si
   aparece `.bits` en otro archivo.
2. Siempre `dc_retain`/`dc_release`, también con números. En `KV64` sobre un
   inmediato no cuesta nada; en `ID32` un número puede ser un slot.
3. Igualdad con `kv_eq` y hash con `kv_hash`, nunca comparando bits: dos
   `2.5` en la arena tienen handles distintos. `kv_same` solo para identidad.
4. `kv_int(int64_t)` decide si un entero es inmediato o va a la arena; el
   código nunca supone un rango.
5. El serializador escribe valores, nunca handles: un `.kbc` es el mismo en
   los dos modos.
6. Los plugins solo usan `kvalue.h` y la API de `KContext`.
7. Nunca `if (!v)` ni `v == NULL` con un `KValue`: usa `kv_is_null(v)`.
