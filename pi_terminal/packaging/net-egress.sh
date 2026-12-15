#!/usr/bin/env bash
# 主进程出站白名单（nftables）。
#
# 为什么按 cgroup 而不是 UID：主程序与用户自己的浏览器、终端、ssh 跑在同一个
# UID 下，按 UID 拦会把这些一起断掉。按 cgroup 只约束终端自己的进程树。
#
# 为什么代理必须在另一个 cgroup：主进程只允许连本地回环与局域网，而代理要出外网。
# 两者同 cgroup 的话规则会把代理也拦掉。所以代理跑在独立 systemd 单元里
# （见 docs/networking.md「系统级兜底」）。
#
# 用法（生产由 orpi-egress-start.sh 按实际终端用户 UID 生成 cgroup 路径）：
#   sudo /opt/orange-pi-terminal/libexec/orange-pi-terminal/net-egress.sh install <cgroup>
#   sudo /opt/orange-pi-terminal/libexec/orange-pi-terminal/net-egress.sh status
#   sudo /opt/orange-pi-terminal/libexec/orange-pi-terminal/net-egress.sh remove
# 例：用户为 alice → user.slice/user-$(id -u alice).slice/user@$(id -u alice).service/app.slice
#
# 注意：nft 的 socket cgroupv2 绑定的是 **cgroup 实例**，不是路径字符串。
# 绑到具体 unit（如 .../pi-module-terminal.service）时，unit 一重启 cgroup 重建，
# 规则就会静默失效（路径退化成数字、计数器不再增长）。所以绑稳定的父级
# app.slice；开机由 orpi-egress.service 加载（见同目录）。
#   sudo ./net-egress.sh status
#   sudo ./net-egress.sh remove
#
# 卸载就是删表；规则只在表存在期间生效，删表立即恢复。
set -euo pipefail

TABLE=orpi_egress
PROXY_PORTS='{ 34001, 34002, 34003, 34004, 34005, 34006, 34007, 34008 }'

usage() {
    sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

[[ $EUID -eq 0 ]] || { echo "需要 root（nftables）" >&2; exit 1; }

# 私网 TCP 放行端口：内置基线（边/云 HTTPS、模块数据面、边 MQTT、配对）
# 加上外置清单 /etc/orange-pi-terminal/egress-tcp-ports（部署时由 product.json
# 的模块端口生成）。外置清单的意义：新增一个模块只需重跑部署，不用改本脚本、
# 更不会因为漏写端口而让终端只看到 "Connection refused"。
EGRESS_TCP_PORTS="${ORPI_EGRESS_TCP_PORTS:-443, 8443, 8444, 4580, 18883}"
EGRESS_PORTS_FILE="/etc/orange-pi-terminal/egress-tcp-ports"
if [[ -r "$EGRESS_PORTS_FILE" ]]; then
    _extra=$(grep -oE '[0-9]{1,5}' "$EGRESS_PORTS_FILE" 2>/dev/null | awk '$1>0 && $1<65536' | sort -un | paste -sd, -)
    [[ -n "$_extra" ]] && EGRESS_TCP_PORTS="$EGRESS_TCP_PORTS, $_extra"
fi
# 去重（保持可读）
EGRESS_TCP_PORTS=$(printf '%s' "$EGRESS_TCP_PORTS" | tr ',' '\n' | tr -d ' ' | awk 'NF' | sort -un | paste -sd, - | sed 's/,/, /g')

case "${1:-}" in
install)
    cgroup="${2:-}"
    [[ -n "$cgroup" ]] || usage
    # 参数会被插值进 nft 规则文本（heredoc），必须校验字符集，
    # 否则 `sudo ./net-egress.sh install 'x"; add rule ...'` 可注入任意 nft 规则（F-07）。
    # 字符集取 systemd unit 名 + cgroup 路径的合法子集：字母数字与 . _ / @ : -。
    # 必须保留 @（user@<uid>.service）与 :（unit 名允许），否则上方用法里的
    # 文档示例 `user.slice/user-<uid>.slice/user@<uid>.service/app.slice` 会被自己拒掉。
    if [[ ${#cgroup} -gt 512 ]] || [[ ! "$cgroup" =~ ^[A-Za-z0-9._/@:-]+$ ]] || [[ "$cgroup" == *..* ]]; then
        echo "非法 cgroup 路径：$cgroup（只允许字母数字与 . _ / @ : -，不含 ..，长度 <= 512）" >&2
        exit 1
    fi
    # 规则里的 level = cgroup 相对路径的层数
    level=$(awk -F/ '{print NF}' <<<"$cgroup")
    nft delete table inet "$TABLE" 2>/dev/null || true
    nft -f - <<EOF
table inet $TABLE {
    chain out {
        type filter hook output priority 0; policy accept;

        # 回环：本地代理（34001-34008）与 systemd-resolved 的 stub 都在这里。
        socket cgroupv2 level $level "$cgroup" ip  daddr 127.0.0.0/8 accept
        socket cgroupv2 level $level "$cgroup" ip6 daddr ::1 accept

        # 私网/链路本地只放行最小必要端口（审计缺陷 4）。原规则对私网全端口 accept，
        # 忘走代理的直连也能通，与文档矛盾：
        #   - 方案 §4.7「代理策略｜只允许局域网 HTTPS（边/云）」；
        #   - docs/networking.md 语义表「目的地边界｜应用开关打开后只允许公网；
        #     本机/私网/链路本地/组播一律拒绝」与「公网边界」段。
        # 保留的两条通道：
        #   1) mDNS 5353/udp —— §4.7 边发现（_orpi-edge._tcp / avahi-browse）；
        #   2a) 边的 MQTT（mt-hypervisor outbox，mTLS 到 edge 的 18883）——
        #       不在白名单里时 app.slice 的出站被 reject with tcp reset，
        #       Qt 侧只看到 "Connection refused"，遥测/建议永远上不了边。
        #   2) advice 通道 443/8443/tcp —— §4.7 的「局域网 HTTPS」（边/云），
        #      与 ProxyServer::targetAllowed 对 advice 的端口约束一致。
        # 其余私网端口落到底部 tcp reject / 全协议 reject。
        socket cgroupv2 level $level "$cgroup" ip  daddr { 192.168.0.0/16, 10.0.0.0/8, 172.16.0.0/12, 169.254.0.0/16 } udp dport 5353 accept
        socket cgroupv2 level $level "$cgroup" ip6 daddr { fe80::/10, fc00::/7 } udp dport 5353 accept
        socket cgroupv2 level $level "$cgroup" ip  daddr { 192.168.0.0/16, 10.0.0.0/8, 172.16.0.0/12, 169.254.0.0/16 } tcp dport { $EGRESS_TCP_PORTS } accept
        socket cgroupv2 level $level "$cgroup" ip6 daddr { fe80::/10, fc00::/7 } tcp dport { $EGRESS_TCP_PORTS } accept

        # 其余一律拒绝：TCP 回 RST（快速失败，不让界面等超时），UDP 直接丢。
        # 拒绝要留痕：应用层只会看到 "Connection refused"，没有这条日志就只能靠猜。
        socket cgroupv2 level $level "$cgroup" meta l4proto tcp counter log prefix "orpi-egress-deny " level warn reject with tcp reset
        socket cgroupv2 level $level "$cgroup" counter reject
    }
}
EOF
    echo "已加载 inet $TABLE，作用域 cgroup=$cgroup (level $level)"
    echo "私网 TCP 放行端口: $EGRESS_TCP_PORTS"
    echo "代理端口 $PROXY_PORTS 在回环内，无需单独放行。"
    ;;
status)
    nft list table inet "$TABLE" 2>/dev/null || echo "未加载"
    ;;
remove)
    nft delete table inet "$TABLE" 2>/dev/null && echo "已卸载" || echo "本来就没有"
    ;;
*)
    usage
    ;;
esac
