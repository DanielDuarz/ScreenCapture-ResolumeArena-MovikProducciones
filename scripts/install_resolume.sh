#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

BUNDLE_SRC="${1:-}"
if [[ -z "${BUNDLE_SRC}" ]]; then
  if [[ -d "${SCRIPT_DIR}/MovikScreenCapture.bundle" ]]; then
    BUNDLE_SRC="${SCRIPT_DIR}/MovikScreenCapture.bundle"
  elif [[ -d "${ROOT_DIR}/build/MovikScreenCapture.bundle" ]]; then
    BUNDLE_SRC="${ROOT_DIR}/build/MovikScreenCapture.bundle"
  else
    echo "Error: MovikScreenCapture.bundle not found."
    echo "Usage: $0 [path/to/MovikScreenCapture.bundle]"
    exit 1
  fi
fi

TARGET_DIR="${HOME}/Documents/Resolume Arena/Extra Effects"
TARGET_BUNDLE="${TARGET_DIR}/MovikScreenCapture.bundle"

mkdir -p "${TARGET_DIR}"

echo "==> Removing any previous version..."
rm -rf "${TARGET_BUNDLE}"

echo "==> Copying MovikScreenCapture.bundle to ${TARGET_DIR}..."
cp -R "${BUNDLE_SRC}" "${TARGET_BUNDLE}"

echo "==> Clearing macOS Gatekeeper quarantine attributes..."
xattr -dr com.apple.quarantine "${TARGET_BUNDLE}" 2>/dev/null || true

echo "==> Applying ad-hoc signature for Apple Silicon..."
codesign --force --deep --sign - "${TARGET_BUNDLE}"

echo ""
echo "Listo! MovikScreenCapture.bundle instalado en:"
echo "  ${TARGET_BUNDLE}"
echo ""
echo "Siguientes pasos:"
echo "  1. Reinicia Resolume Arena 7.16 (si estaba abierto)."
echo "  2. Ve a la pestaña Sources -> arrastra 'Movik Screen Capture' a un clip."
echo "  3. La primera vez, otorga permiso en:"
echo "     Ajustes del Sistema -> Privacidad y seguridad -> Grabación de pantalla y audio del sistema -> Resolume Arena"
echo "     (y reinicia Arena una sola vez tras activar el permiso)."
