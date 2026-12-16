#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
for project in bridge/S3_PiBridge_LinkIt_Host; do
  bash "$ROOT/build_scripts/build_esp32.sh" "$project"
done
if [[ -n "${PI_MODULE_SDKCONFIG:-}" && -n "${PI_MODULE_PACKAGE_DIR:-}" ]]; then
  # 两个模块 × 四种传输模式（LAN-only / BLE-only / 双模 BLE 优先 / 双模 LAN 优先）。
  for module in smart-planter xiaotian; do
    for mode in LAN BLE DUAL_BLE_FIRST DUAL_LAN_FIRST; do
      bash "$ROOT/build_scripts/build_module_variant.sh" "$module" "$mode" \
        "$HOME/esp32_workspace/builds/$module-$mode"
    done
  done
else
  echo "Skipping module variants: set PI_MODULE_SDKCONFIG and PI_MODULE_PACKAGE_DIR for private provisioning."
fi
