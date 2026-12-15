#!/bin/sh
# orange-pi-net-proxy.service 的 ExecStartPre（以 root 运行）。
#
# 目录 /run/orpi-net-proxy 必须是「终端用户可写、代理（DynamicUser）可读」，
# 不能 world-writable。目录属主按 terminal-user 解析，不写死 UID 1000。
set -eu

PREFIX=/opt/orange-pi-terminal
. "$PREFIX/libexec/orange-pi-terminal/orpi-terminal-user.sh"

user="$(orpi_terminal_user)" || {
    echo "orpi-net-proxy: 找不到终端用户；请把用户名写入 $ORPI_TERMINAL_USER_FILE" >&2
    exit 1
}
uid="$(id -u "$user")"
gid="$(id -g "$user")"

install -d -o "$uid" -g "$gid" -m 0755 /run/orpi-net-proxy

policy=/run/orpi-net-proxy/policy.json
# 策略文件缺失或为空时写一份合法的空策略（version 5 与 NetChannels 一致）。
# 已有文件不覆盖：宿主可能已经写入实时策略。
if [ ! -s "$policy" ]; then
    tmp="$(mktemp /run/orpi-net-proxy/.policy.XXXXXX)"
    printf '{"channels":{},"version":5}\n' > "$tmp"
    chown "$uid:$gid" "$tmp"
    chmod 0644 "$tmp"
    mv -f "$tmp" "$policy"
fi
chown "$uid:$gid" "$policy"
chmod 0644 "$policy"
