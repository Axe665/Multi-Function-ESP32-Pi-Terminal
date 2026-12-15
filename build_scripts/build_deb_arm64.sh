#!/usr/bin/env bash
# 交叉打 arm64 的 deb（树莓派用）。x86_64 开发机用 ./build_scripts/build_deb.sh。
#
# Qt 6.5.3 aarch64 是项目自编译的产物（toolchain/qt-6.5.3-aarch64/），
# Debian 源里没有 → 必须随包带，不能让安装时去拉。
#
# 目标发行版是 Debian 12 arm64。库依赖应由 Debian 12 的 dpkg-shlibdeps 生成；
# 若在其它发行版交叉构建，请使用 Debian 12 的 sysroot/chroot，避免把宿主
# （例如 Ubuntu 24.04）的版本化包名写进 arm64 包的 Depends。
#
# 需要四件套（可用环境变量覆盖，默认取 toolchain/ 布局）：
#   ORPI_SYSROOT    Debian 12 aarch64 sysroot
#   ORPI_QT_PREFIX  Qt 6.5.3 aarch64 开发树（构建期 find_package 用）
#   ORPI_HOST_QT    本机 Qt（只要 moc/qmlcachegen/rcc）
#   ORPI_FLITE_ROOT 交叉编译的 flite
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDKROOT="$ROOT/toolchain/qt-6.5.3-aarch64"

export ORPI_SYSROOT="${ORPI_SYSROOT:-$SDKROOT/dist/sdk/pi-sysroot}"
export ORPI_QT_PREFIX="${ORPI_QT_PREFIX:-$SDKROOT/dist/sdk/qt653-arm64}"
export ORPI_HOST_QT="${ORPI_HOST_QT:-/opt/Qt/6.5.3/gcc_64}"
export ORPI_FLITE_ROOT="${ORPI_FLITE_ROOT:-$SDKROOT/dist/sdk/flite-aarch64}"

# 分卷在 Release 上；本地也可能已经有解好的单文件，两种都认。
if [ ! -e "$ORPI_SYSROOT" ] || [ ! -e "$ORPI_QT_PREFIX" ]; then
    echo "交叉 SDK 未就位，尝试按 tools/artifacts.manifest 从 Release 拉取…"
    "$ROOT/tools/fetch_artifacts.sh"
fi

for p in "$ORPI_SYSROOT" "$ORPI_QT_PREFIX" "$ORPI_HOST_QT" "$ORPI_FLITE_ROOT"; do
    [[ -e "$p" ]] || {
        echo "缺少 $p" >&2
        echo "解包 toolchain/qt-6.5.3-aarch64/artifacts/sdk/ 下的分卷，或设置对应环境变量" >&2
        exit 1
    }
done

# dev SDK 只带 include/lib/cmake，配置期 Qt 仍会校验 plugins/qml 里的插件目标；
# 缺了会在 find_package(Qt6 Gui) 直接失败。从运行时交付包里补上这两块。
if [ ! -d "$ORPI_QT_PREFIX/plugins" ] || [ ! -d "$ORPI_QT_PREFIX/qml" ]; then
    RUNTIME="$SDKROOT/artifacts/orpi-qt653-pi3.tar.zst"
    if [ ! -f "$RUNTIME" ] && ls "$SDKROOT/artifacts"/orpi-qt653-pi3.tar.zst.part00 >/dev/null 2>&1; then
        cat "$SDKROOT/artifacts"/orpi-qt653-pi3.tar.zst.part* > "$RUNTIME"
    fi
    [ -f "$RUNTIME" ] || {
        echo "缺少 $ORPI_QT_PREFIX/plugins 且找不到运行时包 $RUNTIME" >&2
        exit 1
    }
    TMP_QT="$(mktemp -d)"
    tar --zstd -xf "$RUNTIME" -C "$TMP_QT"
    RUNTIME_ROOT="$(find "$TMP_QT" -maxdepth 4 -type d -name qt653-arm64 | head -n1)"
    for d in plugins qml; do
        [ -d "$ORPI_QT_PREFIX/$d" ] || cp -a "$RUNTIME_ROOT/$d" "$ORPI_QT_PREFIX/"
    done
    rm -rf "$TMP_QT"
fi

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
echo "交叉构建 arm64 deb（Qt 取 $ORPI_QT_PREFIX，随包安装到 /opt/orange-pi-terminal/qt）"
exec dpkg-buildpackage -b -aarm64 -us -uc -d "$@"
