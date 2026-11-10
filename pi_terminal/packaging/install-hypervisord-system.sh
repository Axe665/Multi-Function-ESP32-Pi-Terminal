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
