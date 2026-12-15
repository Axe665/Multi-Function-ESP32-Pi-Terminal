#!/usr/bin/env bash
# 安装验收：确认 /opt 布局、systemd 沙箱、helper、网络策略与 egress 规则真的可用。
# 这些检查基本只读；egress/nft 检查需要 root，用户级 file-daemon 活跃检查需普通用户。
# 任何一项 [FAIL] 都说明部署不完整，不允许宣称完成。
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HEADLESS="${HEADLESS:-0}"
for arg in "$@"; do
    [ "$arg" = "--headless" ] && HEADLESS=1
done
PREFIX="${PREFIX:-/opt/orange-pi-terminal}"
HEADLESS_PREFIX="${HEADLESS_PREFIX:-/opt/orange-pi-headless}"
MODULE_ROOT="$PREFIX/lib/orange-pi-terminal/modules"
TERMINAL_USER_FILE="${ORPI_TERMINAL_USER_FILE:-/etc/orange-pi-terminal/terminal-user}"
fail=0
ok()   { printf '  [ OK ] %s\n' "$1"; }
bad()  { printf '  [FAIL] %s\n' "$1"; fail=1; }
skip() { printf '  [skip] %s\n' "$1"; }
has()  { "$@" >/dev/null 2>&1; }

# 取系统单元的 ExecStart / 配置文本，兼容 systemd 正在运行与 chroot 校验。
unit_execstart() {
    local unit=$1 text
    text="$(systemctl show -p ExecStart --value "$unit" 2>/dev/null || true)"
    if [ -z "$text" ]; then
        text="$(systemctl cat "$unit" 2>/dev/null || true)"
    fi
    if [ -z "$text" ]; then
        for f in "/etc/systemd/system/$unit" "/usr/lib/systemd/system/$unit" \
                 "/etc/systemd/system/${unit%@*}@.service" \
                 "/usr/lib/systemd/system/${unit%@*}@.service"; do
            [ -f "$f" ] && text="$text$(cat "$f")"
        done
    fi
    printf '%s' "$text"
}
user_unit_exists() {
    local unit=$1
    [ -f "/etc/systemd/user/$unit" ] || [ -f "/usr/lib/systemd/user/$unit" ] \
        || has systemctl --user cat "$unit"
}
unit_prop() {
    systemctl show "$1" -p "$2" --value 2>/dev/null || true
}

echo "== 1. /opt 产物 =="
if [ "$HEADLESS" = "1" ]; then
    for f in "$HEADLESS_PREFIX/bin/orange_pi_terminal_headless" "$HEADLESS_PREFIX/bin/mtcli" \
             "$HEADLESS_PREFIX/lib/orange-pi-terminal/libterminal_ui.so" \
             "$HEADLESS_PREFIX/qt/lib"; do
        if has test -e "$f"; then ok "$f"; else bad "$f 不存在"; fi
    done
else
    for f in "$PREFIX/bin/orange_pi_terminal" "$PREFIX/bin/network_proxy" \
             "$PREFIX/bin/terminal_kdf_worker" "$PREFIX/bin/orange-pi-file-daemon" \
             "$PREFIX/libexec/orange-pi-terminal/module_worker" \
             "$PREFIX/libexec/orange-pi-terminal/net-policy-helper" \
             "$PREFIX/libexec/orange-pi-terminal/mt-hypervisor" \
             "$PREFIX/libexec/orange-pi-terminal/net-egress.sh" \
             "$PREFIX/libexec/orange-pi-terminal/net-proxy-prepare.sh" \
             "$PREFIX/libexec/orange-pi-terminal/orpi-egress-start.sh" \
             "$PREFIX/libexec/orange-pi-terminal/orpi-terminal-user.sh" \
             "$PREFIX/libexec/orange-pi-terminal/arkpets/character_worker.py" \
             "$PREFIX/lib/orange-pi-terminal/libterminal_ui.so" \
             "$PREFIX/share/orange-pi-terminal/voices" \
             "$PREFIX/share/orange-pi-terminal/redact-dict.txt" \
             "$PREFIX/share/orange-pi-terminal/hypervisor-rules.default.json" \
             "$MODULE_ROOT"; do
        if has test -e "$f"; then ok "$f"; else bad "$f 不存在"; fi
    done
fi

if [ "$HEADLESS" = "1" ]; then
    echo "== headless 模式：只检查 /opt/orange-pi-headless 产物 =="
    echo
    if [ "$fail" -eq 0 ]; then
        echo "验收通过：headless 产物已就位。"
    else
        echo "验收失败：headless 产物不完整。"
    fi
    exit "$fail"
fi

echo "== 2. systemd 单元与真实 ExecStart =="
if [ "$HEADLESS" = "1" ]; then
    skip "headless 包不装 systemd 单元（mt-hypervisor 在 GUI 包）"
else
    for unit in orange-pi-worker@.service orange-pi-net-proxy.service orpi-egress.service \
                mt-hypervisor.service mt-hypervisor.socket; do
        if has systemctl cat "$unit" || has test -f "/usr/lib/systemd/system/$unit" \
            || has test -f "/etc/systemd/system/$unit"; then
            ok "$unit 已安装"
        else
            bad "$unit 未安装"
        fi
    done
    check_exec() {
        local unit=$1 want=$2 body
        body="$(unit_execstart "$unit")"
        if printf '%s' "$body" | grep -qF "$want"; then
            ok "$unit ExecStart 指向 $want"
        else
            bad "$unit ExecStart 不是 $want"
        fi
    }
    check_execpre() {
        local unit=$1 want=$2 body
        body="$(systemctl show -p ExecStartPre --value "$unit" 2>/dev/null || true)"
        if printf '%s' "$body" | grep -qF "$want"; then
            ok "$unit ExecStartPre 指向 $want"
        else
            bad "$unit ExecStartPre 不是 $want"
        fi
    }
    check_exec orange-pi-worker@probe.service "$PREFIX/libexec/orange-pi-terminal/module_worker"
    check_exec orange-pi-net-proxy.service "$PREFIX/bin/network_proxy"
    check_execpre orange-pi-net-proxy.service "$PREFIX/libexec/orange-pi-terminal/net-proxy-prepare.sh"
    check_exec orpi-egress.service "$PREFIX/libexec/orange-pi-terminal/orpi-egress-start.sh"
    check_exec mt-hypervisor.service "$PREFIX/libexec/orange-pi-terminal/mt-hypervisor"

    for unit in pi-module-terminal.service orange-pi-file-daemon.service; do
        if user_unit_exists "$unit"; then
            ok "用户单元 $unit 已安装"
        else
            bad "用户单元 $unit 未安装"
        fi
    done
    worker_paths="$(unit_prop orange-pi-worker@probe.service ReadOnlyPaths)"
    [ -n "$worker_paths" ] || worker_paths="$(unit_execstart orange-pi-worker@probe.service)"
    if printf '%s' "$worker_paths" | grep -qF "$MODULE_ROOT"; then
        ok "worker ReadOnlyPaths/模块根 = $MODULE_ROOT"
    else
        bad "worker 的模块根不是 $MODULE_ROOT"
    fi
fi

echo "== 3. 模块沙箱属性（沙箱是否存在的唯一依据）=="
sandbox_props=$(systemctl show orange-pi-worker@probe.service \
    -p DynamicUser -p PrivateNetwork -p ProtectHome -p ProtectSystem \
    -p NoNewPrivileges -p RestrictAddressFamilies -p ReadOnlyPaths 2>/dev/null || true)
check_prop() {
    local key=$1 want=$2
    if printf '%s\n' "$sandbox_props" | grep -qi "^${key}=${want}"; then
        ok "$key=$want"
    else
        bad "$key 不是 $want（模块沙箱不完整）"
    fi
}
check_prop_has() {
    local key=$1 want=$2
    if printf '%s\n' "$sandbox_props" | grep -qi "^${key}=.*${want}"; then
        ok "$key 含 $want"
    else
        bad "$key 不含 $want（模块沙箱不完整）"
    fi
}
check_prop DynamicUser yes
check_prop PrivateNetwork yes
check_prop ProtectHome yes
check_prop ProtectSystem strict
check_prop NoNewPrivileges yes
check_prop_has RestrictAddressFamilies AF_UNIX
check_prop_has ReadOnlyPaths "$MODULE_ROOT"

echo "== 4. helper 可执行性与真实运行 =="
for helper in "$PREFIX/libexec/orange-pi-terminal/net-policy-helper" \
              "$PREFIX/libexec/orange-pi-terminal/module_worker" \
              "$PREFIX/libexec/orange-pi-terminal/mt-hypervisor"; do
    if [ ! -x "$helper" ]; then
        bad "$helper 不可执行"
        continue
    fi
    ok "$helper 可执行"
    if missing=$(ldd "$helper" 2>&1 | grep 'not found' || true); [ -n "$missing" ]; then
        bad "$helper 缺共享库：$missing"
    else
        ok "$helper ldd 无缺失"
    fi
done
# --check 只做结构校验、不写文件；能返回 OK 说明 Qt 运行库和策略解析都可用。
helper="$PREFIX/libexec/orange-pi-terminal/net-policy-helper"
if out=$(printf '{"schema":"orpi-net-policy-v2","version":2,"apps":{"advice":{"enabled":true}}}\n' \
        | "$helper" --check 2>&1); then
    if printf '%s' "$out" | grep -q '^OK$'; then
        ok "net-policy-helper --check 实际运行通过"
    else
        bad "net-policy-helper --check 输出异常：$out"
    fi
else
    bad "net-policy-helper 无法运行：$out"
fi

echo "== 5. 服务运行状态 =="
if [ "$HEADLESS" = "1" ]; then
    skip "headless 模式跳过 GUI 服务检查"
else
    for svc in orange-pi-net-proxy orpi-egress mt-hypervisor.socket mt-hypervisor; do
        if has systemctl is-active --quiet "$svc"; then ok "$svc 运行中"; else bad "$svc 未运行"; fi
    done
    if [ "$(id -u)" -ne 0 ] && [ -n "${XDG_RUNTIME_DIR:-}" ]; then
        for svc in orange-pi-file-daemon pi-module-terminal; do
            if has systemctl --user is-active --quiet "$svc"; then ok "用户服务 $svc 运行中"; else bad "用户服务 $svc 未运行"; fi
        done
    else
        if user_unit_exists orange-pi-file-daemon.service; then
            ok "file-daemon 为用户级单元（会话内按需启动）"
        else
            bad "file-daemon 用户级单元缺失"
        fi
        skip "以 root 运行时不检查用户级 file-daemon 活跃状态；请以终端用户运行 verify_install.sh"
    fi
fi

echo "== 6. polkit 策略 =="
POLICY_FILE=/usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy
if has test -f "$POLICY_FILE"; then
    ok "network-policy.policy 已安装"
    if has grep -q "<allow_active>yes</allow_active>" "$POLICY_FILE"; then
        ok "改联网权限免密（allow_active=yes）"
    else
        bad "策略仍是 auth_admin：改联网权限会再要一次 root 密码"
    fi
    if has grep -q "<allow_any>no</allow_any>" "$POLICY_FILE" \
        && has grep -q "<allow_inactive>no</allow_inactive>" "$POLICY_FILE"; then
        ok "远程/非活动会话仍被拒绝"
    else
        bad "allow_any/allow_inactive 不再是 no：免密范围被放大了"
    fi
    if grep -q "exec.path.*$PREFIX/libexec/orange-pi-terminal/net-policy-helper" "$POLICY_FILE"; then
        ok "polkit exec.path 指向 /opt helper"
    else
        bad "polkit exec.path 未指向 $PREFIX/libexec/orange-pi-terminal/net-policy-helper"
    fi
else
    bad "polkit 策略缺失（helper 无法授权改规则）"
fi
# /etc/polkit-1/rules.d 通常是 0700 root，普通用户 test 会得到 EACCES；
# 有免密 sudo 就实测文件，否则用 dpkg 清单确认（安装包把该规则作为 conffile 交付）。
worker_rules=/etc/polkit-1/rules.d/50-orpi-worker.rules
if has test -f "$worker_rules" || has sudo -n test -f "$worker_rules" \
    || { command -v dpkg-query >/dev/null 2>&1 && dpkg-query -L orange-pi-terminal 2>/dev/null | grep -qx "$worker_rules"; }; then
    ok "worker polkit 规则已安装"
else
    bad "worker polkit 规则缺失（用户级终端起不了系统级 worker）"
fi

echo "== 7. 网络策略运行目录 =="
if has test -d /run/orpi-net-proxy; then
    ok "net-proxy runtime 目录存在"
    config_user=""
    [ -r "$TERMINAL_USER_FILE" ] && config_user="$(head -n 1 "$TERMINAL_USER_FILE" 2>/dev/null | tr -d '[:space:]')"
    if [ -n "$config_user" ] && id -u "$config_user" >/dev/null 2>&1; then
        want_uid="$(id -u "$config_user")"
        owner_uid="$(stat -c %u /run/orpi-net-proxy 2>/dev/null || echo -1)"
        if [ "$owner_uid" = "$want_uid" ]; then
            ok "/run/orpi-net-proxy 属主为 $config_user (uid=$want_uid)"
        else
            bad "/run/orpi-net-proxy 属主 uid=$owner_uid，应为 $config_user ($want_uid)"
        fi
        mode="$(stat -c %a /run/orpi-net-proxy 2>/dev/null || echo '?')"
        if [ "$mode" = "755" ] || [ "$mode" = "750" ]; then
            ok "/run/orpi-net-proxy 权限 $mode（非 world-writable）"
        else
            bad "/run/orpi-net-proxy 权限 $mode 不安全/不符合预期"
        fi
    else
        bad "无法解析终端用户（$TERMINAL_USER_FILE）"
    fi
else
    bad "/run/orpi-net-proxy 不存在（net-proxy 未启动或未部署）"
fi

echo "== 8. nftables 出站白名单是否实际加载 =="
if [ "$(id -u)" -eq 0 ]; then
    if nft list table inet orpi_egress >/dev/null 2>&1; then
        ok "nftables 表 inet orpi_egress 已加载"
        config_user=""
        [ -r "$TERMINAL_USER_FILE" ] && config_user="$(head -n 1 "$TERMINAL_USER_FILE" 2>/dev/null | tr -d '[:space:]')"
        if [ -n "$config_user" ] && id -u "$config_user" >/dev/null 2>&1; then
            uid="$(id -u "$config_user")"
            if nft list table inet orpi_egress 2>/dev/null | grep -q "user-${uid}.slice/user@${uid}.service/app.slice"; then
                ok "egress 规则绑到实际终端用户 cgroup (uid=$uid)"
            else
                bad "egress 规则未绑定实际终端用户 cgroup (uid=$uid)"
            fi
        else
            bad "无法解析终端用户，不能验证 egress cgroup"
        fi
    else
        bad "nft 表 inet orpi_egress 未加载（orpi-egress 未生效）"
    fi
else
    skip "nftables 规则检查需要 root"
fi

echo "== 9. /usr 旧布局残留 =="
legacy_found=0
for f in /usr/bin/orange_pi_terminal /usr/bin/network_proxy \
         /usr/bin/orange-pi-file-daemon /usr/bin/terminal_kdf_worker \
         /usr/bin/terminal_flite_zh /usr/bin/mt-hypervisor \
         /usr/libexec/orange-pi-terminal/module_worker \
         /usr/libexec/orange-pi-terminal/net-policy-helper \
         /usr/lib/orange-pi-terminal /usr/share/orange-pi-terminal \
         /usr/lib/aarch64-linux-gnu/orange-pi-terminal \
         /usr/lib/x86_64-linux-gnu/orange-pi-terminal \
         /usr/local/sbin/orpi-net-egress.sh /usr/local/sbin/orpi-wifi-failover.sh \
         /usr/local/sbin/orpi-gen-egress-ports.py /usr/local/sbin/orpi-headless-mock.sh; do
    if [ -e "$f" ] || [ -L "$f" ]; then
        bad "旧 /usr 布局残留：$f"
        legacy_found=1
    fi
done
for d in /usr/lib/systemd/system/orange-pi-net-proxy.service.d \
         /usr/lib/systemd/system/orange-pi-file-daemon.service.d \
         /etc/systemd/system/orange-pi-net-proxy.service.d \
         /etc/systemd/system/orange-pi-file-daemon.service.d; do
    for f in "$d/10-policy-bootstrap.conf" "$d/10-deb-paths.conf"; do
        if [ -e "$f" ]; then
            bad "旧 drop-in 残留：$f"
            legacy_found=1
        fi
    done
done
if [ "$legacy_found" -eq 0 ]; then
    ok "未发现 /usr 旧可执行文件/兼容链接/旧 drop-in"
fi

echo
if [ "$fail" -eq 0 ]; then
    echo "验收通过：/opt 布局、沙箱与网络策略均已就位。"
else
    echo "验收失败：部署不完整，不要宣称完成。"
fi
exit "$fail"
