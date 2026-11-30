#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"

echo "==> Configuring MovikScreenCapture (macOS Universal: arm64 + x86_64)..."
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET="13.0"

echo "==> Building MovikScreenCapture.bundle..."
cmake --build "${BUILD_DIR}" --config Release --parallel

BUNDLE_PATH="${BUILD_DIR}/MovikScreenCapture.bundle"
BIN_PATH="${BUNDLE_PATH}/Contents/MacOS/MovikScreenCapture"

echo "==> Ad-hoc signing bundle..."
codesign --force --deep --sign - "${BUNDLE_PATH}"

echo "==> Verifying architectures & exported FFGL symbols..."
lipo -info "${BIN_PATH}"
nm -gU "${BIN_PATH}" | grep -E "(_plugMain|_SetLogCallback)"

echo "==> Running native macOS FFGL smoke test..."
"${BUILD_DIR}/movik_plugin_smoke_test" "${BIN_PATH}"

echo ""
echo "Build complete: ${BUNDLE_PATH}"
echo "To install into Resolume Arena, run: ./scripts/install_resolume.sh"
