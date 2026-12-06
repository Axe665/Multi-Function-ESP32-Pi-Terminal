#!/usr/bin/env bash
set -euo pipefail
# 终端唯一构建入口；其余脚本都调这里。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCE_DIR="$ROOT/pi_terminal"
source "$SOURCE_DIR/scripts/env.sh"
BUILD_DIR="${BUILD_DIR:-$SOURCE_DIR/build-x86}"
cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE:-Debug}" \
    -DCMAKE_INSTALL_PREFIX=/usr "$@"
cmake --build "$BUILD_DIR" --parallel "${JOBS:-2}"
