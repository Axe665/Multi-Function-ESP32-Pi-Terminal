#!/bin/bash
# 在官方 cross-build 配方之上，强制用 Pi sysroot 的 C 库头（避免宿主 glibc 2.39
# 的 __COLD / __isoc23_* 混入，目标是 Debian 12 / glibc 2.36）。
set -euo pipefail

SDKROOT=/home/yuanzingo/文档/deepseek-harness/default-workspace/Multi-Function-ESP32-Pi-Terminal/toolchain/qt-6.5.3-aarch64
PROJ=/home/yuanzingo/文档/deepseek-harness/default-workspace/Multi-Function-ESP32-Pi-Terminal
source "$SDKROOT/cross-build/env.sh"

SYS="$ORPI_SYSROOT"
# 顺序很关键：cmath 用 #include_next <math.h>，只会往「cmath 所在目录之后」
# 继续找。sysroot 的 C 库头必须排在 C++ 头之后（-idirafter），排前面等于看不见。
CXXFLAGS="-nostdinc \
-isystem /usr/aarch64-linux-gnu/include/c++/12.2.0 \
-isystem /usr/aarch64-linux-gnu/include/c++/12.2.0/aarch64-linux-gnu \
-isystem /usr/aarch64-linux-gnu/include/c++/12.2.0/backward \
-isystem /usr/lib/gcc/aarch64-linux-gnu/12.2.0/include \
-isystem /usr/lib/gcc/aarch64-linux-gnu/12.2.0/include-fixed \
-idirafter $SYS/usr/include \
-idirafter $SYS/usr/include/aarch64-linux-gnu"

BUILD="$PROJ/pi_terminal/build-pi653"
# vendored flite 的 configure 不接受带空格的 CC，交叉编译用预构建树覆盖。
FLITE_ROOT="${ORPI_FLITE_ROOT:-$SDKROOT/dist/sdk/flite-aarch64}"
EXTRA=()
[ -d "$FLITE_ROOT" ] && EXTRA+=("-DFLITE_ROOT=$FLITE_ROOT")
rm -rf "$BUILD"

cmake -S "$PROJ/pi_terminal" -B "$BUILD" -G Ninja \
  -DCMAKE_MAKE_PROGRAM=/usr/bin/ninja \
  -DCMAKE_TOOLCHAIN_FILE="$SDKROOT/cross-build/toolchain-pi653.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DTERMINAL_REPAIR_AUDIT=OFF \
  -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib \
  -DCMAKE_C_FLAGS="$CXXFLAGS" -DCMAKE_CXX_FLAGS="$CXXFLAGS" \
  -DVLC_ROOT="$SYS/usr" -DSQLCIPHER_ROOT="$SYS/usr" \
  -DMBEDTLS_ROOT="$SYS/usr" -DOPENSSL_ROOT_DIR="$SYS/usr" \
  -DCMAKE_PREFIX_PATH="$ORPI_QT_PREFIX;$SYS/usr;$SYS/usr/lib/aarch64-linux-gnu/cmake" \
  -DQT_HOST_PATH="$ORPI_HOST_QT" "${EXTRA[@]}"

cmake --build "$BUILD" --parallel 12
echo "=== 产物 ==="
ls -la "$BUILD/orange_pi_terminal" "$BUILD"/lib/orange-pi-terminal/*.so* 2>/dev/null | head
