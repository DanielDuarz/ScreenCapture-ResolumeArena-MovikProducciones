# Movik Screen Capture — Plugin FFGL nativo para Resolume Arena (macOS)

Plugin **FFGL 2.2** nativo de captura de ventana y pantalla para **Resolume Arena 7.4+ (probado para 7.16.0)** en **macOS (Apple Silicon M1–M4 + Intel Universal)**, desarrollado para **Movik Producciones**.

## Arquitectura pensada para eventos en vivo (0% lag, 0% crashes)

- **Zero-Copy GPU (`ScreenCaptureKit` → `IOSurface` → OpenGL 4.1 Core):**
  Captura directamente en la memoria unificada de Apple Silicon (`kCVPixelFormatType_32BGRA` + `CGLTexImageIOSurface2D`) sin copiar píxeles por CPU ni saturar RAM.
- **100% asíncrono (Non-blocking):**
  La enumeración de ventanas, inicio/parada de streams y entrega de frames corren en colas GCD dedicadas. El hilo de render de Resolume (`ProcessOpenGL`) **nunca bloquea** esperando a macOS.
- **Consumo cero en reposo:**
  El stream solo corre cuando el clip está activo (`Connect()`); al expulsar el clip (`Disconnect()`), la captura se detiene inmediatamente (0% GPU/CPU).
- **A prueba de fallos en vivo:**
  - Si la ventana capturada se cierra o cambia de tamaño, el plugin nunca traba ni cierra Resolume: se adapta al nuevo tamaño automáticamente o aplica el modo configurado en **On Signal Lost** (`Clear (Transparent)` o `Hold Last Frame`).
  - Guarda y restaura estrictamente todo el estado OpenGL 4.1 Core (`GLStateGuard`) en cada frame para no interferir con otros efectos ni capas de Arena.
  - Excluye automáticamente ventanas del sistema (Dock, Control Center, Spotlight) y las ventanas del propio Resolume para evitar loops accidentales.

---

## Instalación rápida en Mac (Apple Silicon / Intel)

### Opción 1 — Descargar el `.bundle` ya compilado (sin instalar Xcode)
1. Descarga **`MovikScreenCapture-macOS-Universal.zip`** desde la pestaña **Actions** (último build verde) o **Releases** de este repositorio.
2. Descomprime el `.zip` y abre Terminal en esa carpeta.
3. Ejecuta el instalador (quita automáticamente el quarantine de Gatekeeper, firma ad-hoc y lo copia a la carpeta correcta de Arena):
   ```bash
   ./install_resolume.sh
   ```
   *(O manualmente: copia `MovikScreenCapture.bundle` a `~/Documents/Resolume Arena/Extra Effects/` y ejecuta `xattr -dr com.apple.quarantine ~/Documents/Resolume\ Arena/Extra\ Effects/MovikScreenCapture.bundle`).*

### Opción 2 — Compilar localmente en tu MacBook Pro
Requiere Xcode Command Line Tools (`xcode-select --install`) y CMake (`brew install cmake`):
```bash
./scripts/build_macos.sh
./scripts/install_resolume.sh
```

---

## Permiso obligatorio de macOS (solo la primera vez)

macOS exige permiso explícito para que una app capture otras ventanas:
1. Abre **Resolume Arena 7.16**, ve a **Sources** y arrastra **Movik Screen Capture** a un clip.
2. Dispara el clip o presiona **Refresh Sources**.
3. Ve a **Ajustes del Sistema → Privacidad y seguridad → Grabación de pantalla y audio del sistema** y activa **Resolume Arena**.
4. Reinicia Resolume Arena **una sola vez** para que macOS aplique el permiso.

---

## Parámetros dentro de Resolume Arena

### Grupo `Source`
| Parámetro | Descripción |
|---|---|
| **Capture Mode** | `Window` (ventana específica, incluso tapada por otras) o `Display` (monitor completo / salida secundaria). |
| **Source** | Lista dinámica de ventanas abiertas o pantallas conectadas. Mantiene tu ventana seleccionada aunque cambie el orden al refrescar. |
| **Refresh Sources** | Botón para actualizar la lista de ventanas/pantallas en vivo sin reiniciar Resolume. |

### Grupo `Capture`
| Parámetro | Descripción |
|---|---|
| **Show Cursor** | Muestra u oculta el puntero del mouse en vivo (desactivado por defecto). |
| **Frame Rate** | `30 FPS`, `60 FPS` (recomendado) o `120 FPS`. |
| **Resolution** | `Native (1x)` (nítido y súper ligero), `Retina (2x)` (HiDPI hasta 4K) o `Cap 1080p` (máximo ahorro para shows multi-capa). |
| **On Signal Lost** | Qué hacer si cierran la ventana capturada: `Clear (Transparent)` o `Hold Last Frame`. |

### Grupo `Framing & Crop`
| Parámetro | Descripción |
|---|---|
| **Fit Mode** | `Fit (Keep Aspect)` con fondo transparente, `Fill (Cover)` o `Stretch`. |
| **Crop Left / Right / Top / Bottom** | Recorte directo en GPU para quitar barras de navegador, encabezados de Keynote/PowerPoint o controles de Zoom sin añadir efectos extra. |
