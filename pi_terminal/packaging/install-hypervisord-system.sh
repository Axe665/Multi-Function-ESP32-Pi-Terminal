#!/bin/sh
# Run as root from the repository root: sudo pi_terminal/packaging/install-hypervisord-system.sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BIN=${1:-/tmp/orpi-p0-build/hypervisord}

getent group orpi-hypervisor >/dev/null 2>&1 || groupadd --system orpi-hypervisor
if [ -n "${SUDO_USER:-}" ]; then
    usermod -aG orpi-hypervisor "$SUDO_USER"
fi

install -Dm755 "$BIN" /usr/libexec/orange-pi-terminal/hypervisord

# 目标机若没有系统 Qt（开发机用 /opt/Qt），安装树里的 hypervisord 会缺 Qt 库。
# 构建 rpath 还指向源码树（third_party/deps），系统安装后不能依赖它；
# 这里重设为「安装树库目录 + Qt 目录」，再检查 ldd。
QT_LIB="${ORPI_QT_LIB:-/opt/Qt/6.5.3/gcc_64/lib}"
TRIPLET="$(uname -m)-linux-gnu"
INSTALL_LIB="/usr/lib/$TRIPLET/orange-pi-terminal"
if command -v patchelf >/dev/null 2>&1; then
    NEW_RPATH="$INSTALL_LIB"
    [ -d "$QT_LIB" ] && NEW_RPATH="$NEW_RPATH:$QT_LIB"
    patchelf --set-rpath "$NEW_RPATH" /usr/libexec/orange-pi-terminal/hypervisord
    echo "hypervisord: rpath = $NEW_RPATH"
fi
if ldd /usr/libexec/orange-pi-terminal/hypervisord 2>/dev/null | grep -q "not found"; then
    echo "警告：hypervisord 仍缺共享库；目标机需系统 Qt 或设置 ORPI_QT_LIB" >&2
fi
install -Dm644 "$ROOT/pi_terminal/config/hypervisor-rules.default.json" \
    /usr/share/orange-pi-terminal/hypervisor-rules.default.json
install -Dm644 "$ROOT/pi_terminal/packaging/hypervisord.socket" \
    /etc/systemd/system/hypervisord.socket
install -Dm644 "$ROOT/pi_terminal/packaging/hypervisord.service" \
    /etc/systemd/system/hypervisord.service
install -Dm644 "$ROOT/pi_terminal/packaging/hypervisord.sysusers.conf" \
    /etc/sysusers.d/hypervisord.conf

systemctl daemon-reload
systemctl enable --now hypervisord.socket
systemctl --no-pager status hypervisord.socket
