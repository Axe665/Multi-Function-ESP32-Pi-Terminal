#!/bin/sh
# orpi-egress.service 的 ExecStart（以 root 运行）。
#
# 按实际终端用户的 UID 生成 cgroup 路径，不再写死 user-1000。
# 开机时用户 manager 可能晚于本服务启动，因此等待 app.slice 出现；
# 等不到就失败退出，由 systemd 的 Restart=on-failure 继续重试。
set -eu

PREFIX=/opt/orange-pi-terminal
. "$PREFIX/libexec/orange-pi-terminal/orpi-terminal-user.sh"

user="$(orpi_terminal_user)" || {
    echo "orpi-egress: 找不到终端用户；请把用户名写入 $ORPI_TERMINAL_USER_FILE" >&2
    exit 1
}
uid="$(id -u "$user")"
cgroup="user.slice/user-${uid}.slice/user@${uid}.service/app.slice"

wait_seconds="${ORPI_EGRESS_WAIT_SECONDS:-30}"
elapsed=0
while [ ! -d "/sys/fs/cgroup/$cgroup" ] && [ "$elapsed" -lt "$wait_seconds" ]; do
    sleep 1
    elapsed=$((elapsed + 1))
done

if [ ! -d "/sys/fs/cgroup/$cgroup" ]; then
    echo "orpi-egress: 等待 $cgroup 超时（终端用户 $user 尚未启动图形会话/app.slice）" >&2
    exit 1
fi

exec "$PREFIX/libexec/orange-pi-terminal/net-egress.sh" install "$cgroup"
