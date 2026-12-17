#!/usr/bin/env bash
# 打本机架构的 deb（开发机上是 x86_64，用于装到同架构机器验证）。
#
# Qt 6.5.3 会随包打进 /opt/orange-pi-terminal/qt：
#   - Debian 12 软件源里只有 Qt 6.4，装不了本项目（全项目基线 6.5.3）；
#   - 让安装时再去拉 Qt 在离线/内网环境里必然失败，所以必须随包带。
# 本机 Qt 位置用 ORPI_HOST_QT 覆盖（默认 /opt/Qt/6.5.3/gcc_64）。
#
# 库依赖由 dpkg-shlibdeps 按当前构建发行版生成：Ubuntu 24.04 x86_64 就应在
# Ubuntu 24.04 上跑本脚本，Debian 12 arm64 用 build_deb_arm64.sh 在 Debian 12
# 环境（原生 arm64 或 Debian 12 容器）构建；不要把一侧生成的依赖硬套到另一侧。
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

# 在线音乐：API 的 Node 依赖必须随包/随部署安装。这里只检查依赖是否已安装，
# 缺了就调用项目统一的 npm ci 脚本；不允许静默产出“音乐页 API 没加载”的包。
MUSIC_API="$ROOT/pi_terminal/music_api"
if [ ! -d "$MUSIC_API/node_modules/@neteaseapireborn/api" ]; then
    if command -v npm >/dev/null 2>&1; then
        echo "音乐 API 依赖缺失，执行 install-music-api.sh…"
        bash "$ROOT/pi_terminal/scripts/install-music-api.sh"
    else
        echo "缺少音乐 API 依赖（$MUSIC_API/node_modules），且找不到 npm。" >&2
        echo "请先安装 Node.js/npm 并执行：bash pi_terminal/scripts/install-music-api.sh" >&2
        exit 1
    fi
fi

cd "$ROOT"
echo "构建本机架构 deb（Qt 取 $ORPI_HOST_QT，随包安装到 /opt/orange-pi-terminal/qt）"
exec dpkg-buildpackage -b -us -uc -d "$@"
