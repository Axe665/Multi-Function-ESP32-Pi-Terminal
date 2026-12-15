#!/usr/bin/env bash
# 手动部署到 /opt/orange-pi-terminal（开发/无 deb 场景）。
#
# 正式产物是 deb：Debian 12 arm64 用 arm64 包，Ubuntu 24.04 x86_64 用本机
# deb。已安装 deb 时本脚本默认拒绝运行，避免 /etc 单元与包内单元混在一起。
# 本脚本也不再往 /usr 安装另一套可执行文件；/usr 只有 wrapper、unit、
# polkit、desktop 等系统集成文件。
#
# 做的事：
#   1. cmake --install 到 /opt/orange-pi-terminal（构建目录必须按此前缀配置）
#   2. 安装系统/用户 systemd 单元、polkit、桌面入口
#   3. 解析实际终端用户，写 /etc/orange-pi-terminal/terminal-user
#   4. 建模块根、状态目录，安装并启用 mt-hypervisor
#   5. 启用 net-proxy（唯一代理）、net-egress（两种架构默认启用）与用户级 file-daemon
#   6. 调用 verify_install.sh 做能力验收
#
# 用法：sudo build_scripts/deploy_pi.sh [build-dir]
#       ORPI_ENABLE_EGRESS=0/1 可显式关闭/启用出口白名单（默认 1）
#       ORPI_ENABLE_HEADLESS=1 或 --headless 启用无头单元
#       ORPI_CLEAN_LEGACY_USR=1 清理旧版装在 /usr 的部署副本（仅无 deb 时）
set -euo pipefail

for arg in "$@"; do
    if [ "$arg" = "--headless" ]; then
        ORPI_ENABLE_HEADLESS=1
        export ORPI_ENABLE_HEADLESS
    fi
done
ARGS=()
for arg in "$@"; do
    [ "$arg" = "--headless" ] || ARGS+=("$arg")
done
set -- "${ARGS[@]}"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PREFIX=/opt/orange-pi-terminal
MODULE_ROOT="$PREFIX/lib/orange-pi-terminal/modules"

resolve_build_dir() {
    if [ "$#" -gt 0 ] && [ -n "$1" ]; then
        case "$1" in
            /*) printf '%s' "$1"; return 0 ;;
        esac
        if [ -f "$ROOT/pi_terminal/$1/CMakeCache.txt" ]; then
            printf '%s' "$ROOT/pi_terminal/$1"
        else
            printf '%s' "$ROOT/$1"
        fi
        return 0
    fi
    local candidate
    for candidate in \
        "$ROOT/pi_terminal/build" \
        "$ROOT/pi_terminal/build-x86" \
        "$ROOT/pi_terminal/build-pi653"; do
        if [ -f "$candidate/CMakeCache.txt" ]; then
            printf '%s' "$candidate"
            return 0
        fi
    done
    return 1
}

if ! BUILD="$(resolve_build_dir "$@")"; then
    echo "找不到可用的构建目录（需含 CMakeCache.txt）；已尝试：" >&2
    printf '  %s\n' \
        "$ROOT/pi_terminal/build" \
        "$ROOT/pi_terminal/build-x86" \
        "$ROOT/pi_terminal/build-pi653" >&2
    echo "先编译，或显式传目录：$0 <build-dir>" >&2
    exit 1
fi
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    echo "找不到构建目录 $BUILD，先编译：" >&2
    echo "  cd pi_terminal && cmake -S . -B build-x86 -DCMAKE_INSTALL_PREFIX=$PREFIX -DCMAKE_BUILD_TYPE=Release && cmake --build build-x86 -j8" >&2
    exit 1
fi

# helper/package_tool 与 polkit exec.path 在配置期按 CMAKE_INSTALL_PREFIX 烘焙，
# 安装时改 --prefix 不会改二进制里的路径（历史上因此出现 helper 指向 /usr）。
BUILD_PREFIX="$(sed -n 's/^CMAKE_INSTALL_PREFIX:PATH=//p' "$BUILD/CMakeCache.txt" | head -n 1)"
if [ "$BUILD_PREFIX" != "$PREFIX" ]; then
    echo "构建目录安装前缀是 '$BUILD_PREFIX'，与统一布局 '$PREFIX' 不一致。" >&2
    echo "按 /opt 重新配置后再部署（不要用 --prefix 静默重定位）：" >&2
    echo "  cmake -S \"$ROOT/pi_terminal\" -B \"$BUILD\" -DCMAKE_INSTALL_PREFIX=$PREFIX -DCMAKE_BUILD_TYPE=Release" >&2
    echo "  cmake --build \"$BUILD\" --parallel 8" >&2
    exit 1
fi

# ---- 混合安装检测（提权之前，尽早失败）-------------------------------------
if command -v dpkg-query >/dev/null 2>&1; then
    if dpkg-query -W -f='${Status}\n' orange-pi-terminal 2>/dev/null \
            | grep -q '^install ok installed$'; then
        if [ "${ORPI_DEPLOY_ALLOW_WITH_DEB:-0}" != "1" ]; then
            echo "检测到已安装的 orange-pi-terminal deb。deb 是正式产物，不要再叠手动部署。" >&2
            echo "升级请用 apt/dpkg；确需覆盖时显式设置 ORPI_DEPLOY_ALLOW_WITH_DEB=1。" >&2
            exit 1
        fi
    fi
fi
LEGACY_USR=()
for f in /usr/bin/orange_pi_terminal /usr/bin/network_proxy \
         /usr/bin/orange-pi-file-daemon /usr/bin/terminal_kdf_worker \
         /usr/bin/terminal_flite_zh /usr/bin/orange_pi_terminal_headless \
         /usr/libexec/orange-pi-terminal/module_worker \
         /usr/libexec/orange-pi-terminal/net-policy-helper \
         /usr/lib/orange-pi-terminal /usr/share/orange-pi-terminal \
         /usr/local/sbin/orpi-net-egress.sh /usr/local/sbin/orpi-wifi-failover.sh; do
    [ -e "$f" ] && LEGACY_USR+=("$f")
done
if [ "${#LEGACY_USR[@]}" -gt 0 ]; then
    if [ "${ORPI_CLEAN_LEGACY_USR:-0}" != "1" ] && [ "${ORPI_ALLOW_LEGACY_USR:-0}" != "1" ]; then
        echo "检测到旧版安装在 /usr 的残留（会与 /opt 新布局混装）：" >&2
        printf '  %s\n' "${LEGACY_USR[@]}" >&2
        echo "先卸载旧 deb/旧部署，或用 ORPI_CLEAN_LEGACY_USR=1 清理这些副本后再部署。" >&2
        exit 1
    fi
fi

# ---- 出口白名单：两种架构（Pi 与开发机）都默认启用 ----------------------------
case "${ORPI_ENABLE_EGRESS:-1}" in
    0|1) ENABLE_EGRESS="$ORPI_ENABLE_EGRESS" ;;
    *)
        echo "ORPI_ENABLE_EGRESS 只接受 0 或 1（当前值：$ORPI_ENABLE_EGRESS）" >&2
        exit 2
        ;;
esac

# 没有 root 就申请提权，保留部署需要的环境变量。
if [ "$(id -u)" -ne 0 ]; then
    echo "== 需要 root：正在申请提权（会提示输入密码）==" >&2
    exec sudo --preserve-env=ORPI_PRODUCT_CONFIG,ORPI_ENABLE_HEADLESS,ORPI_ENABLE_EGRESS,ORPI_TERMINAL_USER,ORANGE_PI_DEPLOY_DEMO_MODULES,ORPI_QT_LIB,ORPI_CLEAN_LEGACY_USR,ORPI_ALLOW_LEGACY_USR,ORPI_DEPLOY_ALLOW_WITH_DEB -- "$0" "$@"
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

echo "== 1/6 安装到 $PREFIX =="
cmake --install "$BUILD" --prefix "$PREFIX"

# 清理旧部署在 /usr 的副本（仅显式 ORPI_CLEAN_LEGACY_USR=1；deb 已在上方拒绝）。
if [ "${ORPI_CLEAN_LEGACY_USR:-0}" = "1" ]; then
    for f in "${LEGACY_USR[@]}"; do
        rm -rf -- "$f"
    done
    rm -f /usr/local/sbin/orpi-{net-egress.sh,gen-egress-ports.py,wifi-failover.sh,headless-mock.sh}
    rm -rf "/usr/lib/$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || echo x86_64-linux-gnu)/orange-pi-terminal"
    rm -f /etc/systemd/system/orange-pi-{worker@,net-proxy,file-daemon,egress}.service \
          /etc/systemd/system/orpi-wifi-failover.{service,timer}
    rm -f /etc/systemd/system/orange-pi-net-proxy.service.d/10-policy-bootstrap.conf \
          /etc/systemd/system/orange-pi-net-proxy.service.d/10-deb-paths.conf \
          /etc/systemd/system/orange-pi-file-daemon.service.d/10-deb-paths.conf
    echo "已清理 /usr 旧部署副本"
fi

# 内置第三方库（x86_64 开发机；arm64 用系统包或 deb 自带）
LIB_MULTIARCH="$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null \
    || case "$(uname -m)" in x86_64) echo x86_64-linux-gnu;; aarch64|arm64) echo aarch64-linux-gnu;; *) echo "$(uname -m)-linux-gnu";; esac)"
DEPS_LIB_DIR="$ROOT/third_party/deps/lib/$LIB_MULTIARCH"
if [ -d "$DEPS_LIB_DIR" ]; then
    install -d "$PREFIX/lib/orange-pi-terminal"
    for _dep in "$DEPS_LIB_DIR"/*.so*; do
        [ -e "$_dep" ] || continue
        cp -a "$_dep" "$PREFIX/lib/orange-pi-terminal/"
    done
    unset _dep
fi

# 解析实际终端用户并写配置（systemd 单元与 egress 都按它工作）。
USER_HELPER="$PREFIX/libexec/orange-pi-terminal/orpi-terminal-user.sh"
# shellcheck disable=SC1090
[ -r "$USER_HELPER" ] && . "$USER_HELPER"
TERMINAL_USER="${ORPI_TERMINAL_USER:-}"
if [ -z "$TERMINAL_USER" ] && [ -r /etc/orange-pi-terminal/terminal-user ]; then
    TERMINAL_USER="$(head -n 1 /etc/orange-pi-terminal/terminal-user | tr -d '[:space:]')"
fi
if [ -z "$TERMINAL_USER" ] && [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != "root" ]; then
    TERMINAL_USER="$SUDO_USER"
fi
if [ -z "$TERMINAL_USER" ] && command -v getent >/dev/null 2>&1; then
    TERMINAL_USER="$(getent passwd 2>/dev/null | awk -F: '$3>=1000 && $3<65534 && $7 !~ /(nologin|false)$/ {print $1; exit}')"
fi
install -d -m 0755 /etc/orange-pi-terminal
if [ -n "$TERMINAL_USER" ] && id -u "$TERMINAL_USER" >/dev/null 2>&1; then
    if [ ! -s /etc/orange-pi-terminal/terminal-user ]; then
        printf '%s\n' "$TERMINAL_USER" > /etc/orange-pi-terminal/terminal-user
        chmod 0644 /etc/orange-pi-terminal/terminal-user
    fi
    TERMINAL_GROUP="$(id -gn "$TERMINAL_USER")"
else
    echo "警告：找不到常规终端用户；net-proxy/egress 会按 /etc/orange-pi-terminal/terminal-user 解析并可能失败。" >&2
    TERMINAL_USER=root
    TERMINAL_GROUP=root
fi
install -d -m 0755 /var/lib/orange-pi-terminal
install -d -m 0700 -o "$TERMINAL_USER" -g "$TERMINAL_GROUP" /var/lib/orange-pi-terminal/users
install -d -m 0750 -o "$TERMINAL_USER" -g "$TERMINAL_GROUP" /var/lib/orange-pi-terminal/exports

# Qt 运行库 rpath：保留 CMake 的 $ORIGIN 相对路径，补到实际 Qt 目录。
QT_LIB="${ORPI_QT_LIB:-}"
if [ -z "$QT_LIB" ]; then
    QT_DIR="$(sed -n 's/^Qt6_DIR:PATH=//p' "$BUILD/CMakeCache.txt" 2>/dev/null | head -n1)"
    [ -n "$QT_DIR" ] && QT_LIB="${QT_DIR%/cmake/Qt6}"
fi
[ -n "$QT_LIB" ] || QT_LIB=/opt/Qt/6.5.3/gcc_64/lib
ensure_qt_rpath() {
    local file="$1"
    [ -f "$file" ] || return 0
    [ -L "$file" ] && return 0
    if ! command -v patchelf >/dev/null 2>&1; then
        if ldd "$file" 2>/dev/null | grep -q "not found"; then
            echo "  警告：$file 缺共享库，且没有 patchelf" >&2
        fi
        return 0
    fi
    if [ -d "$QT_LIB" ]; then
        local current
        current="$(patchelf --print-rpath "$file" 2>/dev/null || true)"
        if ! printf '%s' "$current" | tr ':' '\n' | grep -qx "$QT_LIB"; then
            patchelf --set-rpath "${current:+$current:}$QT_LIB" "$file"
        fi
    elif ldd "$file" 2>/dev/null | grep -q "not found"; then
        echo "  警告：$file 缺共享库；未找到 $QT_LIB（可用 ORPI_QT_LIB 指定）" >&2
    fi
}
for bin in "$PREFIX/bin/orange_pi_terminal" "$PREFIX/bin/orange_pi_terminal_headless" \
           "$PREFIX/bin/network_proxy" "$PREFIX/bin/orange-pi-file-daemon" \
           "$PREFIX/bin/terminal_kdf_worker" \
           "$PREFIX/libexec/orange-pi-terminal/mt-hypervisor" \
           "$PREFIX/libexec/orange-pi-terminal/module_worker" \
           "$PREFIX/libexec/orange-pi-terminal/net-policy-helper"; do
    ensure_qt_rpath "$bin"
done
shopt -s nullglob
libs=()
for libdir in "$PREFIX/lib/$LIB_MULTIARCH/orange-pi-terminal" \
              "$PREFIX/lib/orange-pi-terminal"; do
    for candidate in "$libdir"/libterminal_*.so.*; do
        libs+=( "$candidate" )
    done
done
shopt -u nullglob
for lib in "${libs[@]}"; do
    ensure_qt_rpath "$lib"
done

echo "== 2/6 systemd 单元与系统集成 =="
UNITS=/etc/systemd/system
USER_UNITS=/etc/systemd/user
install -d "$UNITS" "$USER_UNITS"
for u in orange-pi-worker@.service orange-pi-net-proxy.service orpi-egress.service \
         orpi-wifi-failover.service orpi-wifi-failover.timer orpi-headless.service; do
    install -Dm644 "$ROOT/pi_terminal/packaging/$u" "$UNITS/$u"
done
for u in pi-module-terminal.service orange-pi-file-daemon.service; do
    install -Dm644 "$ROOT/pi_terminal/packaging/$u" "$USER_UNITS/$u"
done
# 旧版系统级 file-daemon 与旧 drop-in 一并清掉。
rm -f "$UNITS/orange-pi-file-daemon.service" \
      "$UNITS/orange-pi-net-proxy.service.d/10-policy-bootstrap.conf" \
      "$UNITS/orange-pi-net-proxy.service.d/10-deb-paths.conf" \
      "$UNITS/orange-pi-file-daemon.service.d/10-deb-paths.conf"
systemctl disable --now orange-pi-file-daemon.service >/dev/null 2>&1 || true
install -Dm755 "$ROOT/pi_terminal/packaging/orange-pi-terminal.sh" /usr/bin/orange-pi-terminal
install -Dm644 "$ROOT/pi_terminal/packaging/50-orpi-worker.rules" /etc/polkit-1/rules.d/50-orpi-worker.rules
# polkit 只扫 /usr/share；策略里的 exec.path 已由 CMake 烘焙成 /opt 路径。
if [ -d "$PREFIX/share/polkit-1/actions" ]; then
    install -d /usr/share/polkit-1/actions
    install -Dm644 "$PREFIX/share/polkit-1/actions/"*.policy /usr/share/polkit-1/actions/
    rm -rf "$PREFIX/share/polkit-1"
fi
install -Dm644 "$ROOT/pi_terminal/packaging/orange-pi-terminal.desktop" \
    /usr/share/applications/orange-pi-terminal.desktop
for _size in 16 24 32 48 64 96 128 256 512; do
    install -Dm644 "$ROOT/resources/icons/png/pi-terminal-icon-${_size}.png" \
        "/usr/share/icons/hicolor/${_size}x${_size}/apps/orange-pi-terminal.png"
done
install -Dm644 "$ROOT/resources/icons/pi-terminal-icon.svg" \
    /usr/share/icons/hicolor/scalable/apps/orange-pi-terminal.svg
# 无头 mock 入口（仅 ORPI_ENABLE_HEADLESS=1 时启用；文件总是安装，便于后续切换）。
install -d -m 0755 "$PREFIX/lib/orange-pi-terminal/tools"
install -m 0644 "$ROOT/pi_terminal/tools/mock_bridge_multi.py" \
    "$PREFIX/lib/orange-pi-terminal/tools/mock_bridge_multi.py"
if [ -f "$ROOT/pi_terminal/tools/mock_module.py" ]; then
    install -m 0755 "$ROOT/pi_terminal/tools/mock_module.py" \
        "$PREFIX/lib/orange-pi-terminal/tools/mock_module.py"
fi
install -m 0755 "$ROOT/pi_terminal/packaging/orpi-headless-mock-bridge.py" \
    "$PREFIX/lib/orange-pi-terminal/tools/orpi-headless-mock-bridge.py"
install -Dm755 "$ROOT/pi_terminal/packaging/orpi-headless-mock.sh" \
    "$PREFIX/libexec/orange-pi-terminal/orpi-headless-mock.sh"

# 私网端口清单（模块 profile / 边端点），有 product config 时生成。
if [ -n "${ORPI_PRODUCT_CONFIG:-}" ] && [ -f "${ORPI_PRODUCT_CONFIG}" ]; then
    "$PREFIX/libexec/orange-pi-terminal/orpi-gen-egress-ports.py" \
        "$ORPI_PRODUCT_CONFIG" /etc/orange-pi-terminal/egress-tcp-ports || true
fi

# HyperVisor（group、state、rules、socket/service）。脚本内部会启用 socket。
echo "== mt-hypervisor（系统级）=="
sh "$ROOT/pi_terminal/packaging/install-hypervisord-system.sh" \
    || { echo "mt-hypervisor 安装失败，检查上一条错误" >&2; exit 1; }

echo "== 3/6 模块目录与可选演示模块 =="
install -d -m 0755 "$MODULE_ROOT"
# 血压假数据模块（module_id 201，仅演示/验收）；生产构建不加载预装包。
BP_SRC="$ROOT/modules/blood-pressure"
BP_SO="$BUILD/modules/example/libexample_module.so"
MOD201_DIR="$MODULE_ROOT/201"
if [ "${ORANGE_PI_DEPLOY_DEMO_MODULES:-0}" = "1" ] && [ -f "$BP_SRC/manifest.json" ] && [ -f "$BP_SO" ]; then
    install -d -m 0755 "$MOD201_DIR"
    install -m 0644 "$BP_SRC/manifest.demo-201.json" "$MOD201_DIR/manifest.json"
    install -m 0755 "$BP_SO" "$MOD201_DIR/libexample_module.so"
    rm -rf "${MOD201_DIR:?}/qml"
    cp -r "$BP_SRC/qml" "$MOD201_DIR/qml"
    chmod -R a+rX "$MOD201_DIR"
    echo "  [ok]   血压假数据模块（201）"
fi
install -d -m 0755 /var/lib/orange-pi-terminal/headless
chown "$TERMINAL_USER:$TERMINAL_GROUP" /var/lib/orange-pi-terminal/headless 2>/dev/null || true

echo "== 4/6 服务 Qt 运行库（系统无匹配 Qt 时）=="
SERVICE_QT_LIB=""
if ! ldconfig -p 2>/dev/null | grep -q 'libQt6Core\.so\.6'; then
    QT_DIR="$(sed -n 's/^Qt6_DIR:PATH=//p' "$BUILD/CMakeCache.txt" 2>/dev/null | head -n1)"
    QT_LIB_DIR=""
    [ -n "$QT_DIR" ] && QT_LIB_DIR="${QT_DIR%/cmake/Qt6}"
    if [ -d "$QT_LIB_DIR" ]; then
        SERVICE_QT_LIB="$PREFIX/lib/orange-pi-terminal/qt"
        install -d "$SERVICE_QT_LIB"
        for bin in "$PREFIX/bin/network_proxy" "$PREFIX/bin/orange-pi-file-daemon" \
                   "$PREFIX/libexec/orange-pi-terminal/mt-hypervisor"; do
            [ -x "$bin" ] || continue
            LD_LIBRARY_PATH="$QT_LIB_DIR:$PREFIX/lib/orange-pi-terminal" ldd "$bin" 2>/dev/null |
                awk -v q="$QT_LIB_DIR/" '$3 ~ q {print $1}'
        done | sort -u | while read -r lib; do
            install -m 0644 "$QT_LIB_DIR/$lib" "$SERVICE_QT_LIB/$lib"
        done
        echo "  服务 Qt 运行库：$SERVICE_QT_LIB（来自 $QT_LIB_DIR）"
    fi
fi
for dropin in /etc/systemd/system/orange-pi-net-proxy.service.d \
              /etc/systemd/system/mt-hypervisor.service.d \
              /etc/systemd/user/orange-pi-file-daemon.service.d; do
    if [ -n "$SERVICE_QT_LIB" ]; then
        install -d "$dropin"
        printf '[Service]\nEnvironment=LD_LIBRARY_PATH=%s:%s\n' \
            "$SERVICE_QT_LIB" "$PREFIX/lib/orange-pi-terminal" > "$dropin/10-sdk-qt.conf"
    else
        rm -f "$dropin/10-sdk-qt.conf"
    fi
done

echo "== 5/6 启用服务 =="
systemctl daemon-reload
systemctl --global enable pi-module-terminal.service orange-pi-file-daemon.service >/dev/null 2>&1 || true
for unit in orange-pi-net-proxy.service orpi-egress.service; do
    systemctl enable "$unit" >/dev/null 2>&1 || true
    systemctl reset-failed "$unit" >/dev/null 2>&1 || true
    systemctl restart "$unit" || echo "  $unit 启动失败，见 journalctl -u $unit"
done
if [ "$ENABLE_EGRESS" = "1" ]; then
    systemctl enable orpi-egress.service >/dev/null 2>&1 || true
    systemctl restart orpi-egress.service || echo "  orpi-egress 加载失败（nft 规则未生效），见 journalctl -u orpi-egress"
else
    systemctl disable --now orpi-egress.service >/dev/null 2>&1 || true
    nft delete table inet orpi_egress 2>/dev/null || true
    echo "  ORPI_ENABLE_EGRESS=0：已停用并清理 orpi_egress 表"
fi
# eth0 只给 SSH 调试：wifi-failover 默认关闭，并停掉旧部署可能启用过的实例。
systemctl disable --now orpi-wifi-failover.timer >/dev/null 2>&1 || true
# 无头单元
if [ "${ORPI_ENABLE_HEADLESS:-0}" = "1" ]; then
    systemctl enable orpi-headless.service >/dev/null 2>&1 || true
    systemctl reset-failed orpi-headless.service >/dev/null 2>&1 || true
    systemctl restart orpi-headless.service || echo "  orpi-headless 启动失败，见 journalctl -u orpi-headless"
else
    systemctl disable --now orpi-headless.service >/dev/null 2>&1 || true
fi
systemctl daemon-reload

echo "== 6/6 验收 =="
VERIFY_ARGS=()
[ "${ORPI_ENABLE_HEADLESS:-0}" = "1" ] && VERIFY_ARGS+=(--headless)
exec "$ROOT/build_scripts/verify_install.sh" "${VERIFY_ARGS[@]}"
