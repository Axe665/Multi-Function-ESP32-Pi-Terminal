#!/bin/sh
# 手动部署（deploy_pi.sh / 开发机）安装 HyperVisor 系统级单元。
# Run as root: sudo pi_terminal/packaging/install-hypervisord-system.sh [mt-hypervisor 可执行文件]
#
# 不带参数时优先用 cmake --install 已经装到 /opt 的二进制，其次用本仓构建产物。
# 不接受 /tmp、/var/tmp、/dev/shm 等全局可写目录下的文件（本地用户可预置投毒），
# 安装前还会校验属主必须是 root 或通过 sudo 调用的那个用户。
# 安装前缀统一 /opt/orange-pi-terminal；deb 包自己的 maintainer scripts 不调用本脚本。
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
PREFIX=/opt/orange-pi-terminal
TARGET="$PREFIX/libexec/orange-pi-terminal/mt-hypervisor"
if [ "$#" -ge 1 ]; then
    BIN=$1
elif [ -x "$TARGET" ]; then
    BIN=$TARGET
else
    BIN=$ROOT/pi_terminal/build-x86/mt-hypervisor
fi

# 规范化成绝对路径：相对路径按当前工作目录解析（与调用者预期一致）。
case "$BIN" in
    /*) ;;
    *) BIN="$(pwd)/$BIN" ;;
esac
# 全局可写目录一律拒装：/tmp 之类任何本地用户都能预置同名文件。
case "$BIN" in
    /tmp/*|/var/tmp/*|/dev/shm/*)
        echo "拒绝安装全局可写目录下的文件：$BIN" >&2
        echo "请指定本仓构建产物，例如 $ROOT/pi_terminal/build-x86/mt-hypervisor" >&2
        exit 1
        ;;
esac
if [ ! -f "$BIN" ]; then
    echo "找不到 mt-hypervisor：$BIN" >&2
    echo "用法：sudo $0 [可执行文件绝对路径]" >&2
    echo "默认值：$TARGET（已安装）或 $ROOT/pi_terminal/build-x86/mt-hypervisor" >&2
    exit 1
fi
# 属主校验：-L 跟随符号链接，防止「链接属主是 root、目标属主是别人」。
BIN_OWNER_UID=$(stat -L -c %u -- "$BIN")
if [ "$BIN_OWNER_UID" -ne 0 ]; then
    if [ -z "${SUDO_USER:-}" ]; then
        echo "拒绝安装：$BIN 属主 uid=$BIN_OWNER_UID（非 root），且未通过 sudo 调用" >&2
        exit 1
    fi
    CALLER_UID=$(id -u "$SUDO_USER" 2>/dev/null || true)
    if [ "$BIN_OWNER_UID" != "$CALLER_UID" ]; then
        echo "拒绝安装：$BIN 属主 uid=$BIN_OWNER_UID，既不是 root 也不是 $SUDO_USER(uid=${CALLER_UID:-未知})" >&2
        exit 1
    fi
fi

# 方案 §4.1：服务/单元/组统一 mt- 前缀；旧 orpi-hypervisor 组保留兼容。
getent group mt-hypervisor >/dev/null 2>&1 || groupadd --system mt-hypervisor
getent group orpi-hypervisor >/dev/null 2>&1 || groupadd --system orpi-hypervisor
TERMINAL_USER=""
if [ -n "${ORPI_TERMINAL_USER:-}" ]; then
    TERMINAL_USER="$ORPI_TERMINAL_USER"
elif [ -r "$PREFIX/libexec/orange-pi-terminal/orpi-terminal-user.sh" ]; then
    # shellcheck disable=SC1091
    . "$PREFIX/libexec/orange-pi-terminal/orpi-terminal-user.sh"
    TERMINAL_USER="$(orpi_terminal_user 2>/dev/null || true)"
elif [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != root ]; then
    TERMINAL_USER="$SUDO_USER"
fi
if [ -n "$TERMINAL_USER" ]; then
    usermod -aG mt-hypervisor "$TERMINAL_USER" >/dev/null 2>&1 || true
    usermod -aG orpi-hypervisor "$TERMINAL_USER" >/dev/null 2>&1 || true
fi

# 方案 §4.2：state 目录在 /var/lib/orange-pi-terminal；先迁旧目录的文件。
OLD_STATE=/var/lib/orpi-hypervisor
NEW_STATE=/var/lib/orange-pi-terminal
install -d -m 0755 "$NEW_STATE"
for f in device-salt device-key analytics.db outbox.jsonl audit.jsonl; do
    if [ -f "$OLD_STATE/$f" ] && [ ! -e "$NEW_STATE/$f" ]; then
        cp -a "$OLD_STATE/$f" "$NEW_STATE/$f"
        echo "state: $OLD_STATE/$f -> $NEW_STATE/$f"
    fi
done
[ -f "$NEW_STATE/device-salt" ] && chown root:root "$NEW_STATE/device-salt" && chmod 0600 "$NEW_STATE/device-salt"
[ -f "$NEW_STATE/device-key" ] && chown root:mt-hypervisor "$NEW_STATE/device-key" && chmod 0640 "$NEW_STATE/device-key"
[ -f "$NEW_STATE/outbox.jsonl" ] && chown root:mt-hypervisor "$NEW_STATE/outbox.jsonl" && chmod 0640 "$NEW_STATE/outbox.jsonl"
[ -f "$NEW_STATE/audit.jsonl" ] && chown root:mt-hypervisor "$NEW_STATE/audit.jsonl" && chmod 0640 "$NEW_STATE/audit.jsonl"

# 只在源与目标不是同一个文件时复制；cmake --install 已经装好时直接复用，
# 避免把安装树里带 $ORIGIN rpath 的二进制覆盖成源码树的绝对路径。
if [ "$BIN" != "$TARGET" ]; then
    install -Dm755 "$BIN" "$TARGET"
fi
# 兼容：旧脚本/旧单元仍可能找 hypervisord。
ln -sf mt-hypervisor "$PREFIX/libexec/orange-pi-terminal/hypervisord"

# 目标机可能没有系统 Qt 6.5.3（开发机用 /opt/Qt）。安装树里的 daemon
# 需要能找到包内私有库与 Qt：rpath 先写 $ORIGIN 相对目录，再补存在的 Qt 目录。
INSTALL_RPATH_BASE='$ORIGIN/../../lib/orange-pi-terminal'
if command -v patchelf >/dev/null 2>&1; then
    NEW_RPATH="$INSTALL_RPATH_BASE"
    for qt_lib in "${ORPI_QT_LIB:-}" \
                  "$PREFIX/lib/orange-pi-terminal/qt" \
                  "$PREFIX/qt/lib" \
                  /opt/Qt/6.5.3/gcc_64/lib; do
        [ -n "$qt_lib" ] && [ -d "$qt_lib" ] || continue
        case ":$NEW_RPATH:" in
            *":$qt_lib:"*) ;;
            *) NEW_RPATH="$NEW_RPATH:$qt_lib" ;;
        esac
    done
    patchelf --set-rpath "$NEW_RPATH" "$TARGET"
    echo "mt-hypervisor: rpath = $NEW_RPATH"
fi
if ldd "$TARGET" 2>/dev/null | grep -q "not found"; then
    echo "警告：mt-hypervisor 仍缺共享库；目标机需系统 Qt 或设置 ORPI_QT_LIB" >&2
fi
install -Dm644 "$ROOT/pi_terminal/config/hypervisor-rules.default.json" \
    "$PREFIX/share/orange-pi-terminal/hypervisor-rules.default.json"
# 方案 §4.4：规则包目录形态（{models,rules}）；模型目录随模型层落地。
install -Dm644 "$ROOT/pi_terminal/config/hypervisor-rules.default.json" \
    "$PREFIX/share/orange-pi-terminal/rules/hypervisor-rules.default.json"
# 方案 §8.2：文本脱敏词典；之前只有正则，词典缺失。
install -Dm644 "$ROOT/pi_terminal/packaging/redact-dict.txt" \
    "$PREFIX/share/orange-pi-terminal/redact-dict.txt"
# 方案 §4.6：边端地址占位文件；部署时填 ORPI_HV_EDGE_ENDPOINT / ORPI_HV_MQTT_HOST。
install -d /etc/orange-pi-terminal
if [ ! -f /etc/orange-pi-terminal/hypervisor.env ]; then
    cat > /etc/orange-pi-terminal/hypervisor.env <<'ENVEOF'
# 端→边上报地址（留空则只写本地 outbox.jsonl）
# ORPI_HV_EDGE_ENDPOINT=https://edge.local:8443/v1/ingest
# ORPI_HV_EDGE_CA=/etc/orange-pi-terminal/edge-ca.pem
# ORPI_HV_MQTT_HOST=edge.local
# ORPI_HV_MQTT_PORT=8883
# ORPI_HV_MQTT_CA=/etc/orange-pi-terminal/edge-ca.pem
# ORPI_HV_MQTT_CERT=/etc/orange-pi-terminal/device.pem
# ORPI_HV_MQTT_KEY=/etc/orange-pi-terminal/device-key.pem
# 端身份（不设则用 --device-id 默认值 orpi-terminal；边按 orpi/v1/<id>/* 收）
# ORPI_HV_DEVICE_ID=mt-3b-01
# ORPI_HV_EDGE_ID=edge-lab-01
# 三条主题默认按 device_id 生成，需要时再覆盖：
# ORPI_HV_MQTT_STATUS_TOPIC=orpi/v1/mt-3b-01/status
# ORPI_HV_MQTT_CMD_TOPIC=orpi/v1/mt-3b-01/cmd
# ORPI_HV_MQTT_ACK_TOPIC=orpi/v1/mt-3b-01/ack
ENVEOF
    chmod 0644 /etc/orange-pi-terminal/hypervisor.env
fi
if [ ! -f /etc/orange-pi-terminal/terminal.env ]; then
    cat > /etc/orange-pi-terminal/terminal.env <<'ENVEOF'
# 终端 GUI 的端侧配置（方案 §5.9/§4.5）
# ORANGE_PI_EDGE_CA_FINGERPRINT=aa:bb:cc:...
# ORANGE_PI_L1OUT_ENDPOINT=https://edge.local:8443
# ORANGE_PI_L1OUT_CA=/etc/orange-pi-terminal/edge-ca.pem
# ORANGE_PI_L1OUT_CERT=/etc/orange-pi-terminal/device.pem
# ORANGE_PI_L1OUT_KEY=/etc/orange-pi-terminal/device-key.pem
ENVEOF
    chmod 0644 /etc/orange-pi-terminal/terminal.env
fi
# 方案 §4.1 的单元名与 socket 路径统一为 mt-hypervisor；旧 hypervisord.* 只做迁移清理。
install -Dm644 "$ROOT/pi_terminal/packaging/mt-hypervisor.socket" \
    /etc/systemd/system/mt-hypervisor.socket
install -Dm644 "$ROOT/pi_terminal/packaging/mt-hypervisor.service" \
    /etc/systemd/system/mt-hypervisor.service
install -Dm644 "$ROOT/pi_terminal/packaging/mt-hypervisor.sysusers.conf" \
    /etc/sysusers.d/mt-hypervisor.conf
rm -f /etc/sysusers.d/hypervisord.conf

systemctl daemon-reload
# 迁移：旧单元与新的监听同一路径，必须先停用再删除，否则新 socket 起不来。
systemctl disable --now hypervisord.socket hypervisord.service >/dev/null 2>&1 || true
rm -f /etc/systemd/system/hypervisord.socket /etc/systemd/system/hypervisord.service
systemctl daemon-reload
systemctl reset-failed mt-hypervisor.service >/dev/null 2>&1 || true
systemctl enable mt-hypervisor.socket
# 先重建 socket 再重启服务：daemon 的 fd 3 来自 socket 单元，
# 只重启 service 会继续用旧 fd（并且旧实现下还会把 socket 文件删掉）。
systemctl restart mt-hypervisor.socket
systemctl restart mt-hypervisor.service
systemctl --no-pager status mt-hypervisor.socket
