#!/bin/sh
# 终端运行用户的唯一解析入口。
#
# systemd 单元、deb maintainer scripts 与 deploy_pi.sh 都用它决定
# /run/orpi-net-proxy 的属主以及 orpi-egress 绑定的 cgroup。不要在别处再写死
# UID 1000 / raspberrypi：Pi 与开发机的用户名、UID 都可能不同。
#
# 解析顺序：
#   1. 环境变量 ORPI_TERMINAL_USER（显式覆盖，仅用于安装/运维）
#   2. /etc/orange-pi-terminal/terminal-user（安装时写入）
#   3. SUDO_USER（手动 sudo 部署时）
#   4. 第一个 UID >= 1000 且 shell 可登录的普通用户
# 找不到时报错返回，由调用方 fail-closed，不静默挑 root。
ORPI_TERMINAL_USER_FILE="${ORPI_TERMINAL_USER_FILE:-/etc/orange-pi-terminal/terminal-user}"

orpi_terminal_user() {
    _orpi_user=""
    if [ -n "${ORPI_TERMINAL_USER:-}" ]; then
        _orpi_user="$ORPI_TERMINAL_USER"
    fi
    if [ -z "$_orpi_user" ] && [ -r "$ORPI_TERMINAL_USER_FILE" ]; then
        _orpi_user="$(head -n 1 "$ORPI_TERMINAL_USER_FILE" 2>/dev/null | tr -d '[:space:]')"
    fi
    if [ -z "$_orpi_user" ] && [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != "root" ]; then
        _orpi_user="$SUDO_USER"
    fi
    if [ -z "$_orpi_user" ] && command -v getent >/dev/null 2>&1; then
        _orpi_user="$(getent passwd 2>/dev/null | awk -F: '
            $3 >= 1000 && $3 < 65534 && $7 !~ /(nologin|false)$/ { print $1; exit }
        ')"
    fi
    if [ -n "$_orpi_user" ] && id -u "$_orpi_user" >/dev/null 2>&1; then
        printf '%s\n' "$_orpi_user"
        return 0
    fi
    return 1
}
