#!/bin/sh
# 方案 §4.8/§11.1 的历史实现：WiFi 劣化时切有线。
#
# 注意：终端日常不使用 eth0，eth0 只留给 SSH 调试。因此本单元与 timer
# 默认不 enable，也不作为正常联网方案；模块网络绝不能经 Pi 转发上公网
# （AP/转发语义不属于本脚本）。仅在运维显式启用时运行。
#
# 由 orpi-wifi-failover.timer 每 5 s 调用一次。判定比 link down 更宽：
#   - WiFi 接口没连上 → 立即尝试有线；
#   - WiFi 仍连着但连续 3 次探测失败（约 15 s）→ 切有线；
#   - 有线已激活 / 无有线连接 → 不动。
# 探测目标可用 ORPI_FAILOVER_PROBE 覆盖（默认网关优先，其次 1.1.1.1）。
# 环境变量：ORPI_WIFI_IF（默认 wlan0）、ORPI_ETH_IF（默认 eth0）、
#           ORPI_FAILOVER_FAILS（默认 3）、ORPI_FAILOVER_STATE（默认 /run/orpi-wifi-failover）、
#           ORPI_FAILOVER_MQTT_MISS（默认 /run/orpi-wifi-failover/mqtt-miss）。
set -eu

WIFI_IF="${ORPI_WIFI_IF:-wlan0}"
ETH_IF="${ORPI_ETH_IF:-eth0}"
NEED_FAILS="${ORPI_FAILOVER_FAILS:-3}"
STATE="${ORPI_FAILOVER_STATE:-/run/orpi-wifi-failover}"
# daemon 的 MQTT keepalive 连续丢包会写这个标记（MqttClient.cpp 固定写该路径）；
# 覆盖它只为把测试指到临时目录，生产不设置该变量。
MQTT_MISS="${ORPI_FAILOVER_MQTT_MISS:-/run/orpi-wifi-failover/mqtt-miss}"
PROBE="${ORPI_FAILOVER_PROBE:-}"

command -v nmcli >/dev/null 2>&1 || exit 0

log() { logger -t orpi-wifi-failover -- "$*" 2>/dev/null || true; }

# 没有 WiFi 接口（开发机/纯有线部署）时完全不动：否则会把“无 WiFi”误判成掉线。
nmcli -t -f DEVICE device status 2>/dev/null | grep -qx "$WIFI_IF" || exit 0

device_connected() {
    nmcli -t -f DEVICE,STATE device status 2>/dev/null | grep -qx "$1:connected"
}

# 有线已激活：不再干预，清计数。
if device_connected "$ETH_IF"; then
    rm -f "$STATE"
    exit 0
fi

# 找一条有线连接名（type=802-3-ethernet）。
ETH_CONN="$(nmcli -t -f NAME,TYPE connection show 2>/dev/null \
    | awk -F: '$2=="802-3-ethernet" {print $1; exit}')"
[ -n "$ETH_CONN" ] || exit 0

fail_count=0
[ -f "$STATE" ] && fail_count="$(cat "$STATE" 2>/dev/null || echo 0)"
case "$fail_count" in ''|*[!0-9]*) fail_count=0 ;; esac

bring_up_wired() {
    if nmcli connection up "$ETH_CONN" ifname "$ETH_IF" >/dev/null 2>&1; then
        log "wired up: $ETH_CONN on $ETH_IF"
        rm -f "$STATE"
    else
        log "wired up failed: $ETH_CONN on $ETH_IF"
    fi
}

# 方案 §0.2-8：daemon 的 MQTT keepalive 连续丢包会写这个标记；
# 它比 ICMP 更能反映"网关可达但 broker 不可达"，见到就立即切有线。
if [ -f "$MQTT_MISS" ]; then
    log "mqtt keepalive miss, switching to wired"
    rm -f "$MQTT_MISS"
    bring_up_wired
    exit 0
fi

if device_connected "$WIFI_IF"; then
        # 已连上：做一次探测（网关优先），失败才累计。
        target="$PROBE"
        if [ -z "$target" ]; then
            target="$(ip route show default dev "$WIFI_IF" 2>/dev/null \
                | awk '{print $3; exit}')"
            [ -n "$target" ] || target="1.1.1.1"
        fi
        if ping -c 1 -W 2 -I "$WIFI_IF" "$target" >/dev/null 2>&1; then
            rm -f "$STATE"
            exit 0
        fi
        fail_count=$((fail_count + 1))
        printf '%s' "$fail_count" > "$STATE"
        if [ "$fail_count" -ge "$NEED_FAILS" ]; then
            log "wifi degraded ($fail_count probes failed), switching to wired"
            bring_up_wired
        fi
else
    # 没连上 WiFi：立即切有线。
    log "wifi down, switching to wired"
    bring_up_wired
fi
