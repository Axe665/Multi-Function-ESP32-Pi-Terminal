#!/usr/bin/env bash
set -euo pipefail
# Build the developer firmware against the already-fixed platform service.
# The caller supplies private sdkconfig and package inputs; nothing is flashed.
#
# MODE 与 docs/design/module-ble-transport.md §6 对齐：
#   LAN            fixed_hotspot_lan，BT 关闭，包通道 data
#   BLE            fixed_ble，BT 打开，包通道 hotspot_lan
#   DUAL_BLE_FIRST dual_ble_first，BT 打开，包通道 data
#   DUAL_LAN_FIRST dual_lan_first，BT 打开，包通道 data
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODULE_PROJECT="${1:-}"
MODE="${2:-}"
BUILD_DIR="${3:-}"
case "$MODE" in
  LAN|BLE|DUAL_BLE_FIRST|DUAL_LAN_FIRST) ;;
  *) MODE="" ;;
esac
if [[ -z "$MODE" || -z "$MODULE_PROJECT" || -z "$BUILD_DIR" ]]; then
  echo "Usage: module-devkit/firmware-build.sh MODULE_PROJECT LAN|BLE|DUAL_BLE_FIRST|DUAL_LAN_FIRST BUILD_DIR" >&2
  exit 2
fi
if [[ ! -d "$MODULE_PROJECT" ]]; then
  echo "Module project not found: $MODULE_PROJECT" >&2; exit 2
fi
MODULE_PROJECT="$(cd "$MODULE_PROJECT" && pwd)"
# 独立 SDK/模板模块的固件在 <project>/firmware；仓库内模块（modules/<名>/esp）。
if [[ -f "$MODULE_PROJECT/firmware/CMakeLists.txt" ]]; then
  FIRMWARE_PROJECT="$MODULE_PROJECT/firmware"
elif [[ -f "$MODULE_PROJECT/esp/CMakeLists.txt" ]]; then
  FIRMWARE_PROJECT="$MODULE_PROJECT/esp"
else
  echo "No firmware project at $MODULE_PROJECT/firmware or $MODULE_PROJECT/esp" >&2; exit 2
fi
: "${MODULE_SDK_DIR:=$ROOT/sdk}"
: "${PI_MODULE_SDKCONFIG:?Set PI_MODULE_SDKCONFIG to a private provisioned sdkconfig}"
: "${PI_MODULE_PACKAGE_DIR:?Run module_devkit.py prepare-firmware first}"
if [[ ! -f "$PI_MODULE_SDKCONFIG" ]]; then
  echo "Missing private sdkconfig: $PI_MODULE_SDKCONFIG" >&2; exit 2
fi
if [[ ! -d "$PI_MODULE_PACKAGE_DIR" ]]; then
  echo "Missing signed embedded package directory: $PI_MODULE_PACKAGE_DIR" >&2; exit 2
fi
# 转成绝对路径，避免 idf.py 切换工程目录后 -D 参数解析到别处。
PI_MODULE_SDKCONFIG="$(cd "$(dirname "$PI_MODULE_SDKCONFIG")" && pwd)/$(basename "$PI_MODULE_SDKCONFIG")"
PI_MODULE_PACKAGE_DIR="$(cd "$PI_MODULE_PACKAGE_DIR" && pwd)"
export MODULE_SDK_DIR
export PI_MODULE_SDKCONFIG
export PI_MODULE_PACKAGE_DIR
for package_file in embedded_package.json embedded_package.tar.zst; do
  if [[ ! -f "$PI_MODULE_PACKAGE_DIR/$package_file" ]]; then
    echo "Missing $PI_MODULE_PACKAGE_DIR/$package_file" >&2; exit 2
  fi
  cp "$PI_MODULE_PACKAGE_DIR/$package_file" "$FIRMWARE_PROJECT/$package_file"
done
mkdir -p "$BUILD_DIR"
BUILD_DIR="$(cd "$BUILD_DIR" && pwd)"
MODE_SDKCONFIG="$BUILD_DIR/sdkconfig.private"
python3 - "$PI_MODULE_SDKCONFIG" "$MODE_SDKCONFIG" "$MODE" "$FIRMWARE_PROJECT" <<'PY'
from pathlib import Path
import sys
source, destination, mode, firmware = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], Path(sys.argv[4])
kconfig_files = (
    firmware / "Kconfig",
    firmware / "Kconfig.projbuild",
    firmware / "main" / "Kconfig",
    firmware / "main" / "Kconfig.projbuild",
)
kconfig_text = "\n".join(p.read_text(errors="ignore") for p in kconfig_files if p.is_file())
if "APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN" in kconfig_text:
    transport_style = "app_pi"
elif "MODULE_TRANSPORT_BLE" in kconfig_text:
    transport_style = "module"
else:
    raise SystemExit(f"无法识别 {firmware} 的 transport Kconfig 符号（期望 APP_PI_TRANSPORT_* 或 MODULE_TRANSPORT_*）")

bt_enabled = mode != "LAN"
package_hotspot = mode == "BLE"
values = {
    "CONFIG_BT_ENABLED": "y" if bt_enabled else "n",
    "CONFIG_BT_NIMBLE_ENABLED": "y" if bt_enabled else "n",
    "CONFIG_BT_BLUEDROID_ENABLED": "n",
    "CONFIG_BT_NIMBLE_NVS_PERSIST": "y" if bt_enabled else "n",
}
if transport_style == "app_pi":
    transport_by_mode = {
        "LAN": "CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN",
        "BLE": "CONFIG_APP_PI_TRANSPORT_FIXED_BLE",
        "DUAL_BLE_FIRST": "CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST",
        "DUAL_LAN_FIRST": "CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST",
    }
    selected = transport_by_mode[mode]
    for key in transport_by_mode.values():
        values[key] = "y" if key == selected else "n"
    if "APP_PI_PACKAGE_DATA" in kconfig_text:
        values["CONFIG_APP_PI_PACKAGE_DATA"] = "n" if package_hotspot else "y"
        values["CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP"] = "y" if package_hotspot else "n"
else:
    # 旧 devkit 模板只有 MODULE_TRANSPORT_BLE/LAN 两个选项；双模模式按优先级
    # 映射到其中一个，仅用于保留模板构建兼容，不支持双模语义。
    values["CONFIG_MODULE_TRANSPORT_BLE"] = "y" if mode in ("BLE", "DUAL_BLE_FIRST") else "n"
    values["CONFIG_MODULE_TRANSPORT_LAN"] = "y" if mode in ("LAN", "DUAL_LAN_FIRST") else "n"

# 旧两模式符号与旧模板符号在切换工程时可能残留在私有 sdkconfig 里，统一清掉。
obsolete = {
    "CONFIG_APP_PI_TRANSPORT_BLE",
    "CONFIG_APP_PI_TRANSPORT_LAN",
    "CONFIG_MODULE_TRANSPORT_BLE",
    "CONFIG_MODULE_TRANSPORT_LAN",
}
lines = [line for line in source.read_text().splitlines()
         if not any(line.startswith(key + "=") or line == "# " + key + " is not set"
                    for key in set(values) | obsolete)]
lines.extend(f"{key}={value}" if value == "y" else f"# {key} is not set" for key, value in values.items())
destination.write_text("\n".join(lines) + "\n")
destination.chmod(0o600)
PY
exec idf.py -C "$FIRMWARE_PROJECT" -B "$BUILD_DIR" \
  -DSDKCONFIG="$MODE_SDKCONFIG" \
  -DPI_MODULE_PACKAGE_DIR="$PI_MODULE_PACKAGE_DIR" build
