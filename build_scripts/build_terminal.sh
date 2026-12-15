#!/usr/bin/env bash
set -euo pipefail
# 终端唯一构建入口；其余脚本都调这里。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SOURCE_DIR="$ROOT/pi_terminal"
source "$SOURCE_DIR/scripts/env.sh"
HEADLESS=0
TEST_PREINSTALLED=0
ARGS=()
for arg in "$@"; do
    if [ "$arg" = "--headless" ]; then
        HEADLESS=1
    elif [ "$arg" = "--test-preinstalled" ]; then
        # 仅演示/离线测试：启用宿主模块目录预装包旁路。生产构建不要传这个参数。
        TEST_PREINSTALLED=1
    else
        ARGS+=("$arg")
    fi
done
if [ -z "${BUILD_DIR:-}" ]; then
    if [ "$HEADLESS" = "1" ]; then
        BUILD_DIR="$SOURCE_DIR/build-headless"
    elif [ "$TEST_PREINSTALLED" = "1" ]; then
        BUILD_DIR="$SOURCE_DIR/build-test-preinstalled"
    else
        BUILD_DIR="$SOURCE_DIR/build-x86"
    fi
fi
CMAKE_EXTRA=()
if [ "$HEADLESS" = "1" ]; then
    CMAKE_EXTRA+=("-DTERMINAL_BUILD_GUI=OFF")
fi
if [ "$TEST_PREINSTALLED" = "1" ]; then
    CMAKE_EXTRA+=("-DORANGE_PI_TEST_PREINSTALLED=ON")
fi
cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE:-Debug}" \
    -DCMAKE_INSTALL_PREFIX=/usr "${CMAKE_EXTRA[@]}" "${ARGS[@]}"
cmake --build "$BUILD_DIR" --parallel "${JOBS:-2}"
