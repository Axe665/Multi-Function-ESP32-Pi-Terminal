#!/usr/bin/env bash
set -euo pipefail
# 终端唯一构建入口；其余脚本都调这里。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCE_DIR="$ROOT/pi_terminal"
source "$SOURCE_DIR/scripts/env.sh"
HEADLESS=0
ARGS=()
for arg in "$@"; do
    if [ "$arg" = "--headless" ]; then
        HEADLESS=1
    else
        ARGS+=("$arg")
    fi
done
BUILD_DIR="${BUILD_DIR:-$SOURCE_DIR/build-x86}"
CMAKE_EXTRA=()
if [ "$HEADLESS" = "1" ]; then
    BUILD_DIR="${BUILD_DIR:-$SOURCE_DIR/build-headless}"
    CMAKE_EXTRA+=("-DTERMINAL_BUILD_GUI=OFF")
fi
cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE:-Debug}" \
    -DCMAKE_INSTALL_PREFIX=/usr "${CMAKE_EXTRA[@]}" "${ARGS[@]}"
cmake --build "$BUILD_DIR" --parallel "${JOBS:-2}"
