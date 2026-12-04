#!/bin/bash
# 在官方 cross-build 配方之上，强制用 Pi sysroot 的 C 库头（避免宿主 glibc 2.39
# 的 __COLD / __isoc23_* 混入，目标是 Debian 12 / glibc 2.36）。
set -euo pipefail

SDKROOT=/home/yuanzingo/文档/deepseek-harness/default-workspace/Multi-Function-ESP32-Pi-Terminal/toolchain/qt-6.5.3-aarch64
PROJ=/home/yuanzingo/文档/deepseek-harness/default-workspace/Multi-Function-ESP32-Pi-Terminal
source "$SDKROOT/cross-build/env.sh"

SYS="$ORPI_SYSROOT"
# 目标机是 Debian 12 / GCC 12。用更高版本 GCC 编译会引用目标 libstdc++
# 没有的 CXXABI/GLIBCXX 符号（GCC 16 还会缺 __cxa_call_terminate）。
# 因此编译器优先取 ORPI_CROSS_PREFIX（env.sh 已支持 -12 包装），否则才用系统默认。
CXX_BIN="${ORPI_CROSS_PREFIX}g++"
[ -x "$CXX_BIN" ] || CXX_BIN="$(command -v aarch64-linux-gnu-g++)"
CXX_VER="$("$CXX_BIN" -dumpfullversion 2>/dev/null || echo 12.2.0)"
echo "cross g++: $CXX_BIN ($CXX_VER)"
# 头路径让编译器自己报（-nostdinc 下必须显式列）。只取 C++/GCC 的 5 个路径，
# 排除宿主的 aarch64-linux-gnu/include：那是 glibc 2.39 的 C 头，会把
# __isoc23_* 带进产物。C 库头统一用 sysroot（-idirafter）。
CXXFLAGS="-nostdinc"
while read -r inc; do
    case "$inc" in
        */aarch64-linux-gnu/include) continue ;;  # 宿主 glibc C 头，跳过
    esac
    [ -d "$inc" ] && CXXFLAGS+=" -isystem $inc"
done < <("$CXX_BIN" -E -x c++ /dev/null -v 2>&1 \
    | awk '/#include <...> search starts here:/{f=1;next} /End of search list/{f=0} f{print $1}')
CXXFLAGS+=" -idirafter $SYS/usr/include -idirafter $SYS/usr/include/aarch64-linux-gnu"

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
