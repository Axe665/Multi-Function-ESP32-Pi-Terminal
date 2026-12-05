#!/usr/bin/env bash
# 打本机架构的 deb（开发机上是 x86_64，用于装到同架构机器验证）。
#
# Qt 6.5.3 会随包打进 /opt/orange-pi-terminal/qt：
#   - Debian 12 软件源里只有 Qt 6.4，装不了本项目（全项目基线 6.5.3）；
#   - 让安装时再去拉 Qt 在离线/内网环境里必然失败，所以必须随包带。
# 本机 Qt 位置用 ORPI_HOST_QT 覆盖（默认 /opt/Qt/6.5.3/gcc_64）。
#
# 要出树莓派用的 arm64 包，用 ./build_scripts/build_deb_arm64.sh。
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

export ORPI_HOST_QT="${ORPI_HOST_QT:-/opt/Qt/6.5.3/gcc_64}"
[[ -d "$ORPI_HOST_QT" ]] || {
    echo "缺少 host Qt: $ORPI_HOST_QT" >&2
    echo "全项目基线是 Qt 6.5.3；用 aqtinstall 装一份，或设置 ORPI_HOST_QT 指向已有 6.5.3。" >&2
    exit 1
}
"$ORPI_HOST_QT/bin/qmake" -query QT_VERSION | grep -q '^6\.5' || {
    echo "$ORPI_HOST_QT 不是 Qt 6.5.x，CMake 会直接拒绝（find_package(Qt6 6.5 REQUIRED)）" >&2
    exit 1
}

cd "$ROOT"
echo "构建本机架构 deb（Qt 取 $ORPI_HOST_QT，随包安装到 /opt/orange-pi-terminal/qt）"
exec dpkg-buildpackage -b -us -uc -d "$@"
