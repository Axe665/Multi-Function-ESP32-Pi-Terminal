#!/usr/bin/env bash
set -euo pipefail

# 构建 modules/<模块名>/esp 下的模块固件；不烧录。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODULE="${1:-smart-planter}"
shift || true
PROJECT="$ROOT/modules/$MODULE/esp"

if [[ ! -d "$PROJECT" ]]; then
    printf 'Unknown module: %s (no modules/%s/esp)\n' "$MODULE" "$MODULE" >&2
    exit 2
fi
if ! command -v idf.py >/dev/null 2>&1; then
    printf 'ESP-IDF is not exported; source export.sh first.\n' >&2
    exit 127
fi
if [[ -z "${PI_MODULE_SDKCONFIG:-}" || ! -f "$PI_MODULE_SDKCONFIG" ]]; then
    printf 'Set PI_MODULE_SDKCONFIG to the private provisioned sdkconfig.\n' >&2
    exit 2
fi
# 嵌入包默认就在模块自己的 esp/ 下（modules/<名>/esp/embedded_package.*）。
PACKAGE_DIR="${PI_MODULE_PACKAGE_DIR:-$PROJECT}"
if [[ ! -f "$PACKAGE_DIR/embedded_package.json" || ! -f "$PACKAGE_DIR/embedded_package.tar.zst" ]]; then
    printf 'Set PI_MODULE_PACKAGE_DIR to a directory containing the signed embedded package files.\n' >&2
    exit 2
fi

BUILD_DIR="${ESP_BUILD_DIR:-$HOME/esp32_workspace/builds/$MODULE}"
exec idf.py -C "$PROJECT" -B "$BUILD_DIR" \
    -DSDKCONFIG="$PI_MODULE_SDKCONFIG" \
    -DPI_MODULE_PACKAGE_DIR="$PACKAGE_DIR" build "$@"
