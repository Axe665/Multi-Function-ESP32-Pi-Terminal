#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 固件源码有两种布局：独立固件仓 <repo>/esp/，本仓快照 <repo>/esp/。
# 只认一种会让快照里的构建直接 -C 到不存在的目录（与 tools/sync_module_devkit.py 同口径）。
ESP_ROOT="$ROOT/esp"
if [[ ! -d "$ESP_ROOT" && -d "$ROOT/esp" ]]; then
  ESP_ROOT="$ROOT/esp"
fi
PROJECT="${1:?Usage: build_esp32.sh PROJECT [idf.py arguments ...]}"
shift
# 兼容旧名字：桥板一直在 esp/bridge/ 下，只写板名时补全目录。
[[ "$PROJECT" == "S3_PiBridge_LinkIt_Host" ]] && PROJECT="bridge/S3_PiBridge_LinkIt_Host"
if [[ ! -d "$ESP_ROOT/$PROJECT" ]]; then
  echo "Unknown ESP32 project: $PROJECT（$ESP_ROOT 下没有这个目录）" >&2
  exit 2
fi
command -v idf.py >/dev/null || { echo "ESP-IDF is not exported; source export.sh first." >&2; exit 127; }
BUILD_DIR="${ESP_BUILD_DIR:-$HOME/esp32_workspace/builds/$PROJECT}"
if [[ -n "${ESP_SDKCONFIG:-}" ]]; then
  exec idf.py -C "$ESP_ROOT/$PROJECT" -B "$BUILD_DIR" -DSDKCONFIG="$ESP_SDKCONFIG" build "$@"
fi
exec idf.py -C "$ESP_ROOT/$PROJECT" -B "$BUILD_DIR" build "$@"
