#!/usr/bin/env bash
# 把 xiaotian 的签名插件包放进固件工程根，供 EMBED_FILES 内嵌。
#
# 与 module-devkit/module_devkit.py prepare-firmware 等价，只是固定了本模块路径。
# 前置：先打出 signed-package（package.json + package.tar.zst）。
#
#   python3 module-devkit/module_devkit.py stage modules/xiaotian \
#       pi_terminal/build-aarch64-clang/modules/xiaotian/package <stage-dir> --arch aarch64
#   python3 module-devkit/tools/package_tool.py build <stage-dir> <signed-dir> <私钥.pem> aarch64
#   modules/xiaotian/firmware/prepare-package.sh <signed-dir>
set -euo pipefail

FIRMWARE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SIGNED="${1:?用法: prepare-package.sh <signed-package 目录>}"

for f in package.json package.tar.zst; do
    [ -f "$SIGNED/$f" ] || { echo "缺少 $SIGNED/$f" >&2; exit 1; }
done

cp -f "$SIGNED/package.json"      "$FIRMWARE_DIR/embedded_package.json"
cp -f "$SIGNED/package.tar.zst"   "$FIRMWARE_DIR/embedded_package.tar.zst"

echo "已内嵌:"
sha256sum "$FIRMWARE_DIR/embedded_package.json" "$FIRMWARE_DIR/embedded_package.tar.zst"
