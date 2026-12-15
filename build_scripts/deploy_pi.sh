#!/usr/bin/env bash
# 运行时依赖：配对与 mDNS 发现需要 avahi-utils（avahi-browse/publish）。
# 目标机缺它时给出安装提示，不自动装。
if ! command -v avahi-browse >/dev/null 2>&1; then
    echo "[warn] 缺少 avahi-utils（配对/mDNS 发现依赖）：sudo apt install avahi-utils" >&2
fi
# 把编译产物部署成系统安装（需要 root）。幂等，可重复执行。
#
# 做的事：
#   1. cmake --install 到 /usr（二进制、共享库、声库、music-api、模块工具）
#   2. 安装 4 个 systemd 单元 + 1 个 drop-in：worker@.service、net-proxy、
#      file-daemon、orpi-egress（内核出站白名单）；net-proxy 的策略引导在主单元的
#      ExecStartPre 里（旧 drop-in 已废弃）
#   3. 安装 polkit 策略（允许 net-policy-helper 改 nftables）
#   4. 建模块只读目录
#   5. 启用并启动 net-proxy 与 file-daemon；orpi-egress 仅在目标机（aarch64）
#      启用，开发机跳过并清理旧规则（见下方 ENABLE_EGRESS）
#   6. 自检并打印状态
#
# 用法：sudo build_scripts/deploy_pi.sh [build-dir]
#       不传 build-dir 时自动探测 pi_terminal/{build,build-x86,build-pi653}（取第一个已配置的）。
#       ORPI_ENABLE_EGRESS=0/1 可强制跳过/启用出口白名单。
set -euo pipefail

# --headless 等价于 ORPI_ENABLE_HEADLESS=1；两种写法都支持。
for arg in "$@"; do
    if [ "$arg" = "--headless" ]; then
        ORPI_ENABLE_HEADLESS=1
        export ORPI_ENABLE_HEADLESS
    fi
done
ARGS=()
for arg in "$@"; do
    [ "$arg" = "--headless" ] || ARGS+=("$arg")
done
set -- "${ARGS[@]}"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 构建目录：显式传参优先；不传时自动探测。AGENTS.md 写的是 pi_terminal/build
# （cmake -B build），实际开发机常用 build-x86，写死一个必然踩空。
resolve_build_dir() {
    if [ "$#" -gt 0 ] && [ -n "$1" ]; then
        case "$1" in
            /*) printf '%s' "$1"; return 0 ;;
        esac
        # 相对路径先按 pi_terminal/ 解析，再退回仓库根目录。
        # 不能直接交给 cmake --install 按 cwd 解析：仓库根目录历史上出现过
        # 同名的旧构建副本（build-x86），会被当成本次构建，装进早已删掉的
        # install 规则（实测报 IModulePlugin.h 找不到）。
        if [ -f "$ROOT/pi_terminal/$1/CMakeCache.txt" ]; then
            printf '%s' "$ROOT/pi_terminal/$1"
        else
            printf '%s' "$ROOT/$1"
        fi
        return 0
    fi
    local candidate
    for candidate in \
        "$ROOT/pi_terminal/build" \
        "$ROOT/pi_terminal/build-x86" \
        "$ROOT/pi_terminal/build-pi653"; do
        if [ -f "$candidate/CMakeCache.txt" ]; then
            printf '%s' "$candidate"
            return 0
        fi
    done
    return 1
}

if ! BUILD="$(resolve_build_dir "$@")"; then
    echo "找不到可用的构建目录（需含 CMakeCache.txt）；已尝试：" >&2
    printf '  %s\n' \
        "$ROOT/pi_terminal/build" \
        "$ROOT/pi_terminal/build-x86" \
        "$ROOT/pi_terminal/build-pi653" >&2
    echo "先编译，或显式传目录：$0 <build-dir>" >&2
    exit 1
fi
PREFIX=/usr
# 演示用血压模块（module_id 201）的安装目录。单独提成常量，rm -rf 前用
# ${VAR:?} 守卫，避免改了安装前缀后 rm 打到空路径（F-15）。
MOD201_DIR="$PREFIX/lib/orange-pi-terminal/modules/201"

# 文档 §13.1：三台终端（Pi 3B / A64-DB-2G / Rock64）是 arm64/armv7，开发机是
# x86_64，同一个部署脚本都要能跑。共享库安装目录随 Debian multiarch triplet
# 变化，不能写死 x86_64-linux-gnu（这是纯部署 bug，不是新增板型配置）。
# 产品口径（v2.3 §13.1）：板型 profile 暂不做，待补 config/boards/*.json；
# 现在只按 triplet 决定路径，三台终端共用同一构建。
detect_multiarch() {
    local triplet=""
    # Debian 系首选 dpkg 自己报告的架构：dpkg --print-architecture 在 dpkg 本体
    # 里，目标机一定有；dpkg-architecture 属于 dpkg-dev，最小镜像可能没装。
    if command -v dpkg >/dev/null 2>&1; then
        case "$(dpkg --print-architecture 2>/dev/null || true)" in
            amd64) triplet=x86_64-linux-gnu ;;
            arm64) triplet=aarch64-linux-gnu ;;
            armhf) triplet=arm-linux-gnueabihf ;;
            armel) triplet=arm-linux-gnueabi ;;
            riscv64) triplet=riscv64-linux-gnu ;;
            i386) triplet=i386-linux-gnu ;;
        esac
    fi
    if [ -z "$triplet" ] && command -v dpkg-architecture >/dev/null 2>&1; then
        triplet="$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || true)"
    fi
    # 连 dpkg 都没有（非 Debian 开发环境）才退回 uname -m。
    if [ -z "$triplet" ]; then
        case "$(uname -m)" in
            x86_64) triplet=x86_64-linux-gnu ;;
            aarch64|arm64) triplet=aarch64-linux-gnu ;;
            armv7l|armv6l|armv8l) triplet=arm-linux-gnueabihf ;;
            riscv64) triplet=riscv64-linux-gnu ;;
            i?86) triplet=i386-linux-gnu ;;
            *) triplet="$(uname -m)-linux-gnu" ;;
        esac
    fi
    printf '%s' "$triplet"
}
# 允许部署方覆盖（例如交叉构建装到自定义前缀时）。
LIB_MULTIARCH="${ORPI_LIB_MULTIARCH:-$(detect_multiarch)}"

# 出口白名单（orpi-egress）只在真机启用：真机上终端由 kiosk/自启动拉起，
# 绑 app.slice 才有意义；开发机上终端是手动启动的，规则会把整个用户会话
# （浏览器、微信、DSH）一起 reject——2026-11-11 本机踩过一次。
# 判定：所有 x86 设备一律视为开发机、不自启；其它架构（aarch64/armv7）视为
# 终端真机。可用 ORPI_ENABLE_EGRESS 强制覆盖；只接受 0/1，空值才回落到架构探测，
# 其它值直接报错（原实现把 `=yes`/`=2` 都当三态外，语义含糊，F-14）。
case "${ORPI_ENABLE_EGRESS:-}" in
    0|1)
        ENABLE_EGRESS="$ORPI_ENABLE_EGRESS"
        ;;
    "")
        case "$(uname -m)" in
            x86_64|i386|i486|i586|i686) ENABLE_EGRESS=0 ;;
            *) ENABLE_EGRESS=1 ;;
        esac
        ;;
    *)
        echo "ORPI_ENABLE_EGRESS 只接受 0 或 1（当前值：$ORPI_ENABLE_EGRESS）" >&2
        exit 2
        ;;
esac

# 构建目录校验放在提权之前：路径错时不该先弹 sudo 密码、再报「找不到构建目录」（F-11）。
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    echo "找不到构建目录 $BUILD，先编译：" >&2
    echo "  cd pi_terminal && source scripts/env.sh && cmake -S . -B build-x86 -DCMAKE_BUILD_TYPE=Release && cmake --build build-x86 -j8" >&2
    echo "  或显式传目录：$0 <build-dir>（现役产物在 pi_terminal/build-x86）" >&2
    exit 1
fi

# 没有 root 就自己申请提权：这一步是必须的，不能跳过。
# 直接跑 ./build_scripts/deploy_pi.sh 即可，脚本会弹出密码提示。
if [ "$(id -u)" -ne 0 ]; then
    echo "== 需要 root：正在申请提权（会提示输入密码）==" >&2
    exec sudo -- "$0" "$@"
fi

echo "== 1/6 安装到 $PREFIX =="
cmake --install "$BUILD" --prefix "$PREFIX"

# 内置第三方库（OpenSSL / mbedTLS / SQLCipher）随仓库分发，目标机不保证有同 SONAME
# 的系统库：Debian 有 libmbedtls14 提供 libmbedcrypto.so.7，Arch 系给的是 mbedtls 3.x
# （SONAME .so.16），装上会直接 not found 起不来。主程序的 RUNPATH 已含
# $ORIGIN/../lib/orange-pi-terminal，把 deps 里的共享库一并放进去自洽即可。
DEPS_LIB_DIR="$ROOT/third_party/deps/lib/$LIB_MULTIARCH"
if [ -d "$DEPS_LIB_DIR" ]; then
    install -d "$PREFIX/lib/orange-pi-terminal"
    for _dep in "$DEPS_LIB_DIR"/*.so*; do
        [ -e "$_dep" ] || continue
        cp -a "$_dep" "$PREFIX/lib/orange-pi-terminal/"
    done
    unset _dep
fi

# 开发机 Qt 在 /opt（目标机是发行版系统 Qt，ldconfig 直接可见）。
# cmake --install 只保留 INSTALL_RPATH（$ORIGIN/...），Qt 路径会丢；
# 这里统一补齐，否则 network_proxy / file-daemon / 主程序都起不来。
QT_LIB="${ORPI_QT_LIB:-/opt/Qt/6.5.3/gcc_64/lib}"
ensure_qt_rpath() {
    local file="$1"
    [ -f "$file" ] || return 0
    [ -L "$file" ] && return 0
    if ! command -v patchelf >/dev/null 2>&1; then
        if ldd "$file" 2>/dev/null | grep -q "not found"; then
            echo "  警告：$file 缺共享库，且没有 patchelf（目标机需系统 Qt）" >&2
        fi
        return 0
    fi
    if [ -d "$QT_LIB" ]; then
        local current
        current="$(patchelf --print-rpath "$file" 2>/dev/null || true)"
        if ! printf '%s' "$current" | tr ':' '\n' | grep -qx "$QT_LIB"; then
            patchelf --set-rpath "${current:+$current:}$QT_LIB" "$file"
            echo "  rpath += $QT_LIB  $file"
        fi
    elif ldd "$file" 2>/dev/null | grep -q "not found"; then
        echo "  警告：$file 缺共享库；未找到 $QT_LIB（可用 ORPI_QT_LIB 指定）" >&2
    fi
}
for bin in "$PREFIX/bin/orange_pi_terminal" "$PREFIX/bin/orange_pi_terminal_headless" \
           "$PREFIX/bin/network_proxy" \
           "$PREFIX/bin/orange-pi-file-daemon" \
           "$PREFIX/libexec/orange-pi-terminal/mt-hypervisor" \
           "$PREFIX/libexec/orange-pi-terminal/module_worker"; do
    ensure_qt_rpath "$bin"
done
# 共享库目录不再写死 x86_64。两个候选都要看：
#   · CMAKE_INSTALL_PREFIX 在配置期决定 GNUInstallDirs 的 LIBDIR：用默认
#     /usr/local 配置时是 lib/，用 /usr 配置时 Debian 才给 multiarch 目录；
#   · 部署又用 `cmake --install --prefix /usr` 重定位，所以两种落点都可能。
shopt -s nullglob
libs=()
for libdir in "$PREFIX/lib/$LIB_MULTIARCH/orange-pi-terminal" \
              "$PREFIX/lib/orange-pi-terminal"; do
    for candidate in "$libdir"/libterminal_*.so.*; do
        libs+=( "$candidate" )
    done
done
shopt -u nullglob
if [ "${#libs[@]}" -eq 0 ]; then
    echo "  警告：$PREFIX/lib/$LIB_MULTIARCH/orange-pi-terminal 与 $PREFIX/lib/orange-pi-terminal 下都没有共享库（triplet=$LIB_MULTIARCH）" >&2
fi
for lib in "${libs[@]}"; do
    ensure_qt_rpath "$lib"
done

echo "== 2/6 systemd 单元 =="
UNITS=/etc/systemd/system
install -Dm644 "$ROOT/pi_terminal/packaging/orange-pi-worker@.service"     "$UNITS/orange-pi-worker@.service"
install -Dm644 "$ROOT/pi_terminal/packaging/orange-pi-net-proxy.service"  "$UNITS/orange-pi-net-proxy.service"
install -Dm644 "$ROOT/pi_terminal/packaging/orange-pi-file-daemon.service" "$UNITS/orange-pi-file-daemon.service"
# 方案 §4.8/§11.1：WiFi 劣化时 30 s 内切有线。
install -Dm755 "$ROOT/pi_terminal/packaging/orpi-wifi-failover.sh" /usr/local/sbin/orpi-wifi-failover.sh
install -Dm644 "$ROOT/pi_terminal/packaging/orpi-wifi-failover.service" "$UNITS/orpi-wifi-failover.service"
install -Dm644 "$ROOT/pi_terminal/packaging/orpi-wifi-failover.timer" "$UNITS/orpi-wifi-failover.timer"
# 代理启动时策略文件不存在 → reloadPolicy() 提前 return，之后宿主写 policy 不热载。
# drop-in 负责先落一份合法空策略（注意 printf 不能用 %s，见文件内注释）。
# 旧版用一个 drop-in 引导策略文件，但它在 DynamicUser 下无权 chown，会把
# policy.json 的属主改成代理用户，宿主反而写不进去。现在由主单元的
# ExecStartPre（+ 前缀，root）统一处理，升级时清掉旧 drop-in。
rm -f "$UNITS/orange-pi-net-proxy.service.d/10-policy-bootstrap.conf"
# 内核出站兜底：按 cgroup 只放行回环与局域网。脚本放 /usr/local/sbin，
# 单元绑 app.slice（不是具体 unit，否则 unit 重启后规则静默失效）。
install -Dm755 "$ROOT/pi_terminal/packaging/net-egress.sh" /usr/local/sbin/orpi-net-egress.sh
# 私网端口清单由当前部署配置生成（模块 profile 的 port / 端点 URL 端口）。
# 这样新增一个模块只跑部署即可，不必再回来改 net-egress.sh 的端口枚举；
# 漏写端口的症状是终端只看到 "Connection refused"，非常难查。
install -Dm755 "$ROOT/pi_terminal/packaging/gen-egress-ports.py" \
    /usr/local/sbin/orpi-gen-egress-ports.py
if [ -n "${ORPI_PRODUCT_CONFIG:-}" ] && [ -f "${ORPI_PRODUCT_CONFIG}" ]; then
    /usr/local/sbin/orpi-gen-egress-ports.py "${ORPI_PRODUCT_CONFIG}" \
        /etc/orange-pi-terminal/egress-tcp-ports || true
fi
install -Dm644 "$ROOT/pi_terminal/packaging/orpi-egress.service" "$UNITS/orpi-egress.service"
# 允许登录用户启停模块 worker 单元（否则无人值守终端起不了沙箱）。
install -Dm644 "$ROOT/pi_terminal/packaging/50-orpi-worker.rules" /etc/polkit-1/rules.d/50-orpi-worker.rules
systemctl daemon-reload

# HyperVisor（方案 §4.1）：socket 组 + 单元 + device-key/analytics 的 state 目录。
# 用户需要重新登录才进入 orpi-hypervisor 组；见早期开发日志（已移除）。
if [ -x "$ROOT/pi_terminal/packaging/install-hypervisord-system.sh" ] && [ -f "$BUILD/mt-hypervisor" ]; then
    echo "== mt-hypervisor（系统级）=="
    sh "$ROOT/pi_terminal/packaging/install-hypervisord-system.sh" "$BUILD/mt-hypervisor" || \
        echo "  mt-hypervisor 安装失败，检查上一条错误"
fi

echo "== 3/6 polkit 策略 =="
POLICY="$BUILD/com.orangepi.terminal.network-policy.policy"
if [ -f "$POLICY" ]; then
    install -Dm644 "$POLICY" /usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy
else
    echo "  跳过：$POLICY 不存在（没配置过？）"
fi

echo "== 4/6 模块目录 =="
# worker 用 ProtectSystem=strict + ReadOnlyPaths 挂载，必须是 root 拥有、只读。
install -d -m 0755 /usr/lib/orange-pi-terminal/modules
# 血压假数据模块（module_id 201，仅演示/验收）：源码在 modules/blood-pressure，
# host 库复用 example。默认不安装；需要显式 ORANGE_PI_DEPLOY_DEMO_MODULES=1，
# 并配合测试构建使用，生产构建不加载预装包。
BP_SRC="$ROOT/modules/blood-pressure"
BP_SO="$BUILD/modules/example/libexample_module.so"
if [ "${ORANGE_PI_DEPLOY_DEMO_MODULES:-0}" = "1" ] && [ -f "$BP_SRC/manifest.json" ] && [ -f "$BP_SO" ]; then
    install -d -m 0755 "$MOD201_DIR"
    install -m 0644 "$BP_SRC/manifest.demo-201.json" "$MOD201_DIR/manifest.json"
    install -m 0755 "$BP_SO" "$MOD201_DIR/libexample_module.so"
    rm -rf "${MOD201_DIR:?MOD201_DIR 未定义或为空}/qml"
    cp -r "$BP_SRC/qml" "$MOD201_DIR/qml"
    chmod -R a+rX "$MOD201_DIR"
    echo "  [ok]   血压假数据模块（201）"
fi
install -d -m 0755 /usr/lib/orange-pi-terminal
# 方案 §4.4：用户库固定在 /var/lib/orange-pi-terminal/users（HyperVisor 只读挂载），
# 导出报告目录固定 /var/lib/orange-pi-terminal/exports；属主给安装者（终端运行用户）。
DB_OWNER="${SUDO_USER:-root}"
install -d -m 0750 -o "$DB_OWNER" -g "$DB_OWNER" /var/lib/orange-pi-terminal/users
install -d -m 0750 -o "$DB_OWNER" -g "$DB_OWNER" /var/lib/orange-pi-terminal/exports

# 方案 §13.1：无头机（A64-DB-2G / Rock64）跑 mock_bridge_multi + mock_module。
# 部署入口 = orpi-headless.service → orpi-headless-mock.sh → mock_bridge_multi.py；
# 带屏机只装文件不启用（避免同一个二进制被两个单元同时拉起）。
# 产品口径：板型 profile 暂不做，待补 config/boards/*.json；两类机器共用本构建。
HEADLESS_TOOLS=/usr/lib/orange-pi-terminal/tools
install -d -m 0755 "$HEADLESS_TOOLS"
install -m 0644 "$ROOT/pi_terminal/tools/mock_bridge_multi.py" "$HEADLESS_TOOLS/mock_bridge_multi.py"
if [ -f "$ROOT/pi_terminal/tools/mock_module.py" ]; then
    install -m 0755 "$ROOT/pi_terminal/tools/mock_module.py" "$HEADLESS_TOOLS/mock_module.py"
fi
install -m 0755 "$ROOT/pi_terminal/packaging/orpi-headless-mock-bridge.py" \
    "$HEADLESS_TOOLS/orpi-headless-mock-bridge.py"
install -Dm755 "$ROOT/pi_terminal/packaging/orpi-headless-mock.sh" \
    /usr/local/sbin/orpi-headless-mock.sh
install -Dm644 "$ROOT/pi_terminal/packaging/orpi-headless.service" \
    "$UNITS/orpi-headless.service"
install -d -m 0750 -o "$DB_OWNER" -g "$DB_OWNER" /var/lib/orange-pi-terminal/headless
systemctl daemon-reload

echo "== 5/6 启用服务 =="
# 开发机常用未装进系统路径的 Qt（SDK / aqtinstall）。net-proxy 与 file-daemon 带
# ProtectHome=yes，读不到家目录里的 Qt，所以把链接期用到的库复制到安装前缀下，
# 再用 drop-in 指过去；系统里已有 Qt6 时不写 drop-in。
SERVICE_QT_LIB=""
if ! ldconfig -p 2>/dev/null | grep -q 'libQt6Core\.so\.6'; then
    QT_DIR="$(sed -n 's/^Qt6_DIR:PATH=//p' "$BUILD/CMakeCache.txt" 2>/dev/null | head -n1)"
    QT_LIB_DIR=""
    # Qt6_DIR 形如 <prefix>/lib/cmake/Qt6，去掉末尾就到 <prefix>/lib
    [ -n "$QT_DIR" ] && QT_LIB_DIR="${QT_DIR%/cmake/Qt6}"
    if [ -d "$QT_LIB_DIR" ]; then
        SERVICE_QT_LIB="$PREFIX/lib/orange-pi-terminal/qt"
        install -d "$SERVICE_QT_LIB"
        for bin in "$PREFIX/bin/network_proxy" "$PREFIX/bin/orange-pi-file-daemon"; do
            [ -x "$bin" ] || continue
            LD_LIBRARY_PATH="$QT_LIB_DIR:$PREFIX/lib/orange-pi-terminal" ldd "$bin" 2>/dev/null |
                awk -v q="$QT_LIB_DIR/" '$3 ~ q {print $1}'
        done | sort -u | while read -r lib; do
            install -m 0644 "$QT_LIB_DIR/$lib" "$SERVICE_QT_LIB/$lib"
        done
        echo "  服务 Qt 运行库：$SERVICE_QT_LIB（来自 $QT_LIB_DIR）"
    fi
fi
for unit in orange-pi-net-proxy orange-pi-file-daemon; do
    dropin="/etc/systemd/system/$unit.service.d"
    if [ -n "$SERVICE_QT_LIB" ]; then
        install -d "$dropin"
        printf '[Service]\nEnvironment=LD_LIBRARY_PATH=%s:%s\n' \
            "$SERVICE_QT_LIB" "$PREFIX/lib/orange-pi-terminal" > "$dropin/10-sdk-qt.conf"
    else
        rm -f "$dropin/10-sdk-qt.conf"
    fi
done
systemctl daemon-reload
# 旧版本曾在缺库/缺 token 时反复重启，systemd 会留下 restart 计数并拒绝再启；
# 每次部署先 reset-failed，避免“修好了但仍显示 failed”。
for unit in orange-pi-net-proxy.service orange-pi-file-daemon.service \
            orpi-wifi-failover.timer; do
    systemctl enable "$unit" >/dev/null 2>&1 || true
    systemctl reset-failed "$unit" >/dev/null 2>&1 || true
done
systemctl restart orange-pi-net-proxy.service  || echo "  net-proxy 启动失败，见 journalctl -u orange-pi-net-proxy"
systemctl restart orange-pi-file-daemon.service || echo "  file-daemon 启动失败，见 journalctl -u orange-pi-file-daemon"
if [ "$ENABLE_EGRESS" = "1" ]; then
    systemctl enable orpi-egress.service >/dev/null 2>&1 || true
    systemctl reset-failed orpi-egress.service >/dev/null 2>&1 || true
    systemctl restart orpi-egress.service || echo "  orpi-egress 加载失败（nft 规则未生效），见 journalctl -u orpi-egress"
else
    # 开发机：不启用出口白名单，并把历史部署留下的规则清掉，否则会把整个
    # 用户会话的出站流量 reject 掉（浏览器、微信、DSH 一起断）。
    systemctl disable orpi-egress.service >/dev/null 2>&1 || true
    systemctl stop orpi-egress.service >/dev/null 2>&1 || true
    if nft list table inet orpi_egress >/dev/null 2>&1; then
        nft delete table inet orpi_egress 2>/dev/null || true
        echo "  已清理旧的 orpi_egress 规则（开发机不启用出口白名单）"
    fi
fi
# 没有 WiFi 接口时脚本自身会 no-op，不会误切有线。
systemctl restart orpi-wifi-failover.timer || echo "  wifi-failover 定时器启动失败，见 journalctl -u orpi-wifi-failover"

# 方案 §13.1：无头机专属单元。带屏机上默认不启用（同一套二进制不能被两个
# 单元同时拉起）；无头机部署时用 ORPI_ENABLE_HEADLESS=1。
if [ "${ORPI_ENABLE_HEADLESS:-0}" = "1" ]; then
    systemctl enable orpi-headless.service >/dev/null 2>&1 || true
    systemctl reset-failed orpi-headless.service >/dev/null 2>&1 || true
    systemctl restart orpi-headless.service || echo "  headless 启动失败，见 journalctl -u orpi-headless"
else
    systemctl disable orpi-headless.service >/dev/null 2>&1 || true
    systemctl stop orpi-headless.service >/dev/null 2>&1 || true
    echo "  无头单元未启用（带屏机；无头机用 ORPI_ENABLE_HEADLESS=1 重新部署）"
fi

echo "== 6/6 自检 =="
ok=0
# 断言直接以命令数组执行，不再拼字符串交给 eval：路径含空格/特殊字符不会破坏语义，
# 断言内容也能被静态审计（与 verify_install.sh 的 F-09 修法保持一致）。
chk() { local desc="$1"; shift; if "$@" >/dev/null 2>&1; then echo "  [ok]   $desc"; else echo "  [缺]   $desc"; ok=1; fi; }
# 多处择一：命中任一即通过（如共享库可能在 lib 或 lib/<multiarch> 下）。
chk_any() {
    local desc="$1"; shift
    local candidate
    for candidate in "$@"; do
        if [ -e "$candidate" ]; then echo "  [ok]   $desc"; return 0; fi
    done
    echo "  [缺]   $desc"
    ok=1
}
if [ "${ORPI_ENABLE_HEADLESS:-0}" = "1" ]; then
    chk "headless 主程序"   test -x "$PREFIX/bin/orange_pi_terminal_headless"
    chk "mtcli"             test -x "$PREFIX/bin/mtcli"
    chk "mt-hypervisor"     test -x "$PREFIX/libexec/orange-pi-terminal/mt-hypervisor"
else
    chk "主程序"           test -x "$PREFIX/bin/orange_pi_terminal"
fi
chk "module_worker"    test -x "$PREFIX/libexec/orange-pi-terminal/module_worker"
chk "net-policy-helper" test -x "$PREFIX/libexec/orange-pi-terminal/net-policy-helper"
chk "network_proxy"    test -x "$PREFIX/bin/network_proxy"
chk "kdf worker"       test -x "$PREFIX/bin/terminal_kdf_worker"
chk_any "共享库" \
    "$PREFIX/lib/orange-pi-terminal/libterminal_ui.so" \
    "$PREFIX/lib/$LIB_MULTIARCH/orange-pi-terminal/libterminal_ui.so"
chk "声库"             test -d "$PREFIX/share/orange-pi-terminal/voices"
chk "polkit 策略"      test -f /usr/share/polkit-1/actions/com.orangepi.terminal.network-policy.policy
chk "模块目录"         test -d /usr/lib/orange-pi-terminal/modules
chk "net-proxy 运行中"  systemctl is-active --quiet orange-pi-net-proxy
# 旧 drop-in（10-policy-bootstrap.conf）已废弃：引导逻辑折进主单元的 ExecStartPre。
# 这条检查留着会让每次部署都报一个假 [缺]，改检查主单元里是否真有那段 ExecStartPre。
chk "net-proxy 引导逻辑" grep -q "orpi-net-proxy/policy.json" /etc/systemd/system/orange-pi-net-proxy.service
if [ "$ENABLE_EGRESS" = "1" ]; then
    chk "orpi-egress 规则" nft list table inet orpi_egress
else
    echo "  [skip] orpi-egress 规则（开发机不启用出口白名单）"
fi
chk "file-daemon 运行中"  systemctl is-active --quiet orange-pi-file-daemon
chk "wifi-failover 定时器" systemctl is-active --quiet orpi-wifi-failover.timer
if [ "${ORPI_ENABLE_HEADLESS:-0}" = "1" ]; then
    chk "headless 运行中"  systemctl is-active --quiet orpi-headless
    chk "mock_bridge_multi 入口" test -x /usr/lib/orange-pi-terminal/tools/orpi-headless-mock-bridge.py
else
    echo "  [skip] headless（带屏机不启用；无头机用 ORPI_ENABLE_HEADLESS=1）"
fi

echo
if [ "$ok" -eq 0 ]; then
    echo "部署完成。运行：orange_pi_terminal"
else
    echo "有缺失项，按上面 [缺] 逐条排查（journalctl -u <单元名>）。"
fi
exit "$ok"
