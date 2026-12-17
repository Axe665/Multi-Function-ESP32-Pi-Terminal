#!/usr/bin/env bash
set -euo pipefail

# 构建指定模块的传输变体，不烧录。
# 模式：LAN=fixed_hotspot_lan，BLE=fixed_ble，DUAL_BLE_FIRST，DUAL_LAN_FIRST。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODULE="${1:-}"
MODE="${2:-}"
BUILD_DIR="${3:-}"
if [[ -z "$MODULE" || ( "$MODE" != "BLE" && "$MODE" != "LAN" && "$MODE" != "DUAL_BLE_FIRST" && "$MODE" != "DUAL_LAN_FIRST" ) || -z "$BUILD_DIR" ]]; then
    printf 'Usage: build_module_variant.sh MODULE LAN|BLE|DUAL_BLE_FIRST|DUAL_LAN_FIRST BUILD_DIR\n' >&2
    exit 2
fi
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
if [[ -z "${PI_MODULE_PACKAGE_DIR:-}" || ! -f "$PI_MODULE_PACKAGE_DIR/embedded_package.json" || ! -f "$PI_MODULE_PACKAGE_DIR/embedded_package.tar.zst" ]]; then
    printf 'Set PI_MODULE_PACKAGE_DIR to the signed embedded package directory.\n' >&2
    exit 2
fi

mkdir -p "$BUILD_DIR"
MODE_SDKCONFIG="$BUILD_DIR/sdkconfig.private"
python3 - "$PI_MODULE_SDKCONFIG" "$MODE_SDKCONFIG" "$MODE" <<'PY'
from pathlib import Path
import sys
source, destination, mode = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
values = {
    "CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN": "y" if mode == "LAN" else "n",
    "CONFIG_APP_PI_TRANSPORT_FIXED_BLE": "y" if mode == "BLE" else "n",
    "CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST": "y" if mode == "DUAL_BLE_FIRST" else "n",
    "CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST": "y" if mode == "DUAL_LAN_FIRST" else "n",
    # 旧两模式符号不再使用，显式从派生配置里移除。
    "CONFIG_APP_PI_TRANSPORT_BLE": "n",
    "CONFIG_APP_PI_TRANSPORT_LAN": "n",
    "CONFIG_APP_PI_PACKAGE_DATA": "y" if mode != "BLE" else "n",
    "CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP": "y" if mode == "BLE" else "n",
    "CONFIG_BT_ENABLED": "y" if mode != "LAN" else "n",
    "CONFIG_BT_NIMBLE_ENABLED": "y" if mode != "LAN" else "n",
    # BLE 配对（Just Works）的 SMP 绑定信息必须持久化，否则模块重启后 BlueZ 仍
    # 记得已配对而模块忘了，链路加密建不起来。LAN 变体不启用 BT，无需此键。
    "CONFIG_BT_NIMBLE_NVS_PERSIST": "y" if mode != "LAN" else "n",
}
lines = [line for line in source.read_text(errors="strict").splitlines()
         if not any(line.startswith(key + "=") or line == "# " + key + " is not set" for key in values)]
for key, value in values.items():
    lines.append(f"{key}={value}" if value == "y" else f"# {key} is not set")
destination.write_text("\n".join(lines) + "\n")
destination.chmod(0o600)
PY

exec idf.py -C "$PROJECT" -B "$BUILD_DIR" \
    -DSDKCONFIG="$MODE_SDKCONFIG" \
    -DPI_MODULE_PACKAGE_DIR="$PI_MODULE_PACKAGE_DIR" build
