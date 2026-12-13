#!/usr/bin/env bash
# 把已签名的 ARM64 包放进 main/，供 EMBED_FILES 内嵌。
# 这两个文件含本机私有 provision 配置，已被 .gitignore 忽略，不进版本库。
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$HERE/../../../module-devkit/artifacts/smart-planter-3.0.0/signed-package"
if [ ! -f "$SRC/package.json" ] || [ ! -f "$SRC/package.tar.zst" ]; then
  echo "缺少签名包：$SRC" >&2
  exit 1
fi
cp "$SRC/package.json" "$HERE/main/embedded_package.json"
cp "$SRC/package.tar.zst" "$HERE/main/embedded_package.tar.zst"
sha256sum "$HERE/main/embedded_package.json" "$HERE/main/embedded_package.tar.zst"
