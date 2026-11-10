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
# 有 patchelf 时把 Qt 目录追加进 rpath；没有就保持构建 rpath 并给出提示。
QT_LIB="${ORPI_QT_LIB:-/opt/Qt/6.5.3/gcc_64/lib}"
if [ -d "$QT_LIB" ] && command -v patchelf >/dev/null 2>&1; then
    CURRENT_RPATH="$(patchelf --print-rpath /usr/libexec/orange-pi-terminal/hypervisord 2>/dev/null || true)"
    if ! printf '%s' "$CURRENT_RPATH" | tr ':' '\n' | grep -qx "$QT_LIB"; then
        patchelf --set-rpath "${CURRENT_RPATH:+$CURRENT_RPATH:}$QT_LIB" \
            /usr/libexec/orange-pi-terminal/hypervisord && \
            echo "hypervisord: rpath 追加 $QT_LIB"
    fi
elif ! ldd /usr/libexec/orange-pi-terminal/hypervisord 2>/dev/null | grep -q "not found"; then
    :
else
    echo "警告：hypervisord 缺共享库；目标机需系统 Qt 或设置 ORPI_QT_LIB 并用 patchelf" >&2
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
