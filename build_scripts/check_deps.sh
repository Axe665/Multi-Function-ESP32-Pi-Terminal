#!/usr/bin/env bash
# 检查编译所需的外部依赖，缺什么就打印对应的安装命令。
#
# 分两类：
#   1) 已经打包进仓库、不需要安装的：OpenSSL / mbedTLS / SQLCipher
#      —— 在 third_party/deps，pi_terminal/CMakeLists.txt 会自动找到。
#   2) 体积太大或与系统绑定、必须由使用者提供的：Qt 6.5.3、GStreamer、X11/OpenGL、Node.js
#      —— 本脚本只做检查并给出命令，不自动执行（避免动到你的系统）。
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
missing=0

say_ok()   { printf '  [ok]   %s\n' "$1"; }
say_miss() { printf '  [缺]   %s\n' "$1"; missing=1; }

echo "== 1. 项目内置依赖（无需安装） =="
VENDOR="$ROOT/third_party/deps"
for item in include/openssl/ssl.h include/mbedtls/ecdsa.h include/sqlcipher/sqlite3.h \
            lib/x86_64-linux-gnu/libcrypto.so lib/x86_64-linux-gnu/libsqlcipher.so; do
    if [ -e "$VENDOR/$item" ]; then say_ok "$item"; else say_miss "$VENDOR/$item"; fi
done

# Python 侧（配包/测试才需要）
for mod in cryptography PIL numpy; do
    if python3 -c "import $mod" >/dev/null 2>&1; then say_ok "python: $mod"; else say_miss "python: $mod（pip install -r pi_terminal/tools/requirements.txt）"; fi
done

echo "== 2. Qt（必需，体积太大不内置）；全项目基线 6.5.3，最低 6.5（6.4.x 已不支持） =="
QT_OK=""
# 作者 SDK 的默认落点（CMakePresets.json 里也指向这里）
for q in "$HOME/.local/share/orange-pi-terminal-sdk/qt/6.5.3/gcc_64" "$HOME/Qt/6.5.3/gcc_64" "/opt/Qt/6.5.3/gcc_64"; do
    [ -x "$q/bin/qmake" ] && QT_OK="$("$q/bin/qmake" -query QT_VERSION 2>/dev/null)" && break
done
# 系统 Qt：Debian/Ubuntu 用 qmake6（/usr/bin/qmake 可能不存在）
if [ -z "$QT_OK" ] && command -v qmake6 >/dev/null 2>&1; then QT_OK="$(qmake6 -query QT_VERSION 2>/dev/null)"; fi
if [ -z "$QT_OK" ] && command -v qmake >/dev/null 2>&1; then QT_OK="$(qmake -query QT_VERSION 2>/dev/null)"; fi
if [ -z "$QT_OK" ] && [ -n "${CMAKE_PREFIX_PATH:-}" ]; then
    for p in $(echo "$CMAKE_PREFIX_PATH" | tr ':' ' '); do
        [ -x "$p/bin/qmake" ] && QT_OK="$("$p/bin/qmake" -query QT_VERSION)" && break
        [ -x "$p/bin/qmake6" ] && QT_OK="$("$p/bin/qmake6" -query QT_VERSION)" && break
    done
fi
QT_TOO_OLD=0
if [ -n "$QT_OK" ]; then
    # 找到 qmake 不等于能配：项目已统一到 Qt 6.5.3，6.4.x（Debian 12 / Ubuntu 24.04
    # 的发行版包）会在 cmake 配置阶段直接失败，所以这里必须真判版本下限。
    QT_MAJOR="$(printf '%s' "$QT_OK" | cut -d. -f1)"
    QT_MINOR="$(printf '%s' "$QT_OK" | cut -d. -f2)"
    if [ "${QT_MAJOR:-0}" -gt 6 ] || { [ "${QT_MAJOR:-0}" -eq 6 ] && [ "${QT_MINOR:-0}" -ge 5 ]; }; then
        say_ok "Qt $QT_OK（满足 >= 6.5）"
    else
        say_miss "Qt $QT_OK 版本过低（项目基线 6.5.3，最低 6.5；6.4.x 已不支持）"
        QT_TOO_OLD=1
    fi
else
    say_miss "Qt 未找到（基线 6.5.3；最低要求 6.5，6.4.x 已不支持）"
    QT_TOO_OLD=1
fi
if [ "$QT_TOO_OLD" = "1" ]; then
    cat <<'TIP'
        发行版自带的 Qt 是 6.4.x，已不在支持范围，必须自行安装 6.5.3：
          a) aqtinstall 命令行（免登录，推荐）：
             python3 -m pip install aqtinstall
             python3 -m aqt install-qt linux desktop 6.5.3 gcc_64 -m qtwebengine qtmultimedia qtimageformats qtshadertools qtconnectivity qtserialport qtscxml
          b) 官方安装器（需要 Qt 账号，选 Desktop gcc_64 + Qt WebEngine）：
             https://www.qt.io/download-qt-installer
          c) 用已有 SDK 的落点（CMakePresets 的 linux-qt653 默认指向 /opt/Qt/6.5.3/gcc_64）：
             export OPI_QT_ROOT=/path/to/6.5.3/gcc_64
         装完确认：<prefix>/bin/qmake -query QT_VERSION  必须 >= 6.5
TIP
fi

echo "== 3. 系统库（Linux 必需） =="
check_pc() {
    if pkg-config --exists "$1" 2>/dev/null; then say_ok "$2"; else say_miss "$2"; fi
}
# Qt Multimedia 运行时需要 GStreamer；开发包只在自编译多媒体后端时才要，所以放宽检查。
if pkg-config --exists gstreamer-1.0 2>/dev/null || ldconfig -p 2>/dev/null | grep -q libgstreamer-1.0; then
    say_ok "GStreamer（运行时）"
else
    say_miss "GStreamer"
fi
check_pc x11        "X11 开发包"
check_pc gl         "OpenGL 开发包"
if [ "$missing" -eq 1 ]; then
    cat <<'TIP'
        缺系统库时（Debian/Ubuntu）：
          sudo apt install -y build-essential cmake ninja-build pkg-config \
               libgl1-mesa-dev libx11-dev libxkbcommon-dev \
               libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
               gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-libav \
               libpulse-dev
        缺系统库时（Arch / CachyOS / Manjaro）：
          sudo pacman -S --needed base-devel cmake ninja pkgconf mesa libx11 libxkbcommon \
               gstreamer gst-plugins-base gst-plugins-good gst-plugins-bad gst-libav \
               libpulse nss libxcomposite libxdamage libxrandr libxtst libcups alsa-lib
TIP
fi

echo "== 4. 功能级依赖（缺了对应功能不可用，不影响编译） =="
check_cmd() {
    if command -v "$1" >/dev/null 2>&1; then say_ok "$2"; else say_miss "$2"; fi
}
# nft：网络策略用 nftables 兜底；没有它出站控制不生效。
check_cmd nft "nft（nftables，网络策略）"
# python3：宠物库（ArkPets）与测试脚本调用 /usr/bin/python3。
check_cmd python3 "python3（宠物库 / 测试脚本）"
# espeak-ng：中文语音播报引擎。
check_cmd espeak-ng "espeak-ng（语音播报）"
# 桌宠（ArkPets）：转换 Spine 模型要 JDK 17，取流要 ffmpeg，离屏预览要 Xvfb。
check_cmd java "openjdk-17-jdk-headless（桌宠 Spine 转换）"
check_cmd ffmpeg "ffmpeg（桌宠取流 / 本地音乐元数据与封面）"
check_cmd xvfb-run "xvfb（无头环境跑 UI 审计与离屏预览）"
# pkexec：Debian 12 从 polkitd 拆出去了，缺它网络策略的两条提权链路 100% 失败。
check_cmd pkexec "pkexec（网络策略提权，Debian 12 需单独装）"
# avahi：mDNS 广播（_orpi-device._tcp）；fonts-noto-cjk 缺了中文界面变方框。
check_cmd avahi-browse "avahi-utils（mDNS 广播与排障）"
if fc-list :lang=zh >/dev/null 2>&1 && [ -n "$(fc-list :lang=zh 2>/dev/null | head -1)" ]; then
    say_ok "中文字体（fonts-noto-cjk）"
else
    say_miss "中文字体 fonts-noto-cjk（中文界面会变方框）"
fi

echo "== 5. 可选 =="
if command -v node >/dev/null 2>&1; then say_ok "Node.js $(node --version)（在线音乐 API）"; else say_miss "Node.js（仅在线音乐需要，可跳过）"; fi
if command -v npm >/dev/null 2>&1; then say_ok "npm $(npm --version)（打包/部署时安装音乐 API 依赖）"; else printf '  [提示] npm 未安装：打包或部署时若 node_modules 缺失，脚本无法自动补齐音乐 API 依赖\n'; fi
if [ -d "$ROOT/pi_terminal/music_api/node_modules/@neteaseapireborn/api" ]; then
    say_ok "音乐 API 依赖（@neteaseapireborn/api）"
else
    printf '  [提示] 音乐 API 依赖未安装：build_deb*.sh / deploy_pi.sh 会自动执行 npm ci（需要 npm）\n'
fi
if command -v udisksctl >/dev/null 2>&1; then say_ok "udisks2（U 盘自动挂载）"; else say_miss "udisks2（U 盘相关功能需要）"; fi

echo
if [ "$missing" -eq 0 ]; then
    echo "全部就绪，可以编译：build_scripts/build_terminal.sh"
else
    echo "还有缺失项，按上面的提示处理后再编译。"
fi
exit "$missing"
