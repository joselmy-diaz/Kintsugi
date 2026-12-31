# 🎋 Kintsugi VM - Virtual Machine con Hot Reload

Máquina virtual cooperativa con scheduler round-robin, hot reload de bytecode/plugins y sistema de monitoreo en tiempo real.

## ✨ Características Principales

- 🔄 **Hot Reload** - Carga automática de bytecode y plugins sin reinicio  
- ⚡ **Scheduler Cooperativo** - Round-robin con quantum configurable  
- 📁 **Monitoreo de Archivos** - Sistema inotify para detección de cambios  
- 🔌 **Sistema de Plugins** - Carga dinámica con reflection de signatures  
- 📊 **Métricas Detalladas** - Estadísticas por VM y subsistema  
- 🚀 **Alto Rendimiento** - Startup ~0.4ms, ejecución 2-20μs/ciclo  

## 📦 Estructura del Proyecto

```
kit/vm/
├── include/monitor/    # Sistema de monitoreo modular
├── src/monitor/        # Implementación de monitoreo
├── src/engine/         # Motor de ejecución
├── docs/               # Documentación completa
└── tools/              # Herramientas (kasm, kdisasm)
```

Ver [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) para arquitectura completa.

## 🚀 Inicio Rápido

```bash
cd build
ninja kintsugiVm
./vm/kintsugiVm
```

## 📚 Documentación

- [ARCHITECTURE.md](docs/ARCHITECTURE.md) - Arquitectura del sistema
- [DAEMON_README.md](DAEMON_README.md) - Guía del demonio

---

Hecho con 💚 por el equipo Kintsugi
