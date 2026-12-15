#!/bin/bash
# 把 cmake --install 的树拆成两个 deb 目录：运行时 + dev。
# 安装前缀统一 /opt/orange-pi-terminal；/usr 只放系统集成文件（wrapper、unit、
# polkit、desktop、icon、sysusers），不再放第二套可执行文件或兼容链接。
set -euo pipefail
ROOT=$1; TMP=$2; PREFIX=$3
MULTIARCH="$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || echo x86_64-linux-gnu)"
PKG="$ROOT/debian/orange-pi-terminal"
DEV="$ROOT/debian/orange-pi-terminal-dev"
SDKROOT="$ROOT/toolchain/qt-6.5.3-aarch64"
QT_CACHE="$ROOT/debian/qt-runtime"

install -d "$PKG/usr/bin" "$PKG/usr/lib/systemd/system" "$PKG/usr/lib/systemd/user" \
          "$PKG/usr/share/polkit-1/actions" "$PKG/etc/polkit-1/rules.d" \
          "$PKG/usr/share/applications" "$DEV/usr/include" "$DEV/usr/lib/"

# 1) 运行时树
install -d "$PKG$PREFIX"
cp -a "$TMP$PREFIX/." "$PKG$PREFIX/"

# 1.1) 测试素材不进包。pi_terminal/tests/media/ 的两个 1080p 回归片是给人工验播放
# 适配用的（约 18 MB），CMake 里本来就没有 install 规则；这里再兜底删一次，
# 避免以后有人给 tests/ 加了 install() 就把视频打进 deb。
find "$PKG$PREFIX" -type f -name '*.mp4' -delete 2>/dev/null || true

# 2) dev 拆分：头文件 / CMake / 静态库
if [ -d "$PKG$PREFIX/include/orange-pi-terminal" ]; then
    install -d "$DEV/usr/include/orange-pi-terminal"
    mv "$PKG$PREFIX/include/orange-pi-terminal"/* "$DEV/usr/include/orange-pi-terminal/"
    rmdir "$PKG$PREFIX/include/orange-pi-terminal" "$PKG$PREFIX/include" 2>/dev/null || true
fi
if [ -d "$PKG$PREFIX/lib/cmake/OrangePiModuleSDK" ]; then
    install -d "$DEV/usr/lib/cmake"
    mv "$PKG$PREFIX/lib/cmake/OrangePiModuleSDK" "$DEV/usr/lib/cmake/"
    rmdir "$PKG$PREFIX/lib/cmake" 2>/dev/null || true
fi
for f in "$PKG$PREFIX"/lib/libpi_module_sdk*; do
    [ -e "$f" ] && mv "$f" "$DEV/usr/lib/$MULTIARCH/"
done

# 3) Qt 运行时：解包一次并缓存
# 架构分支：arm64 用仓库里自编译的 Qt 6.5.3（Debian 源没有 6.5.3，只能随包带）；
# amd64 用本机的 host Qt（同样是 6.5.3，aqtinstall 装的），路径由 ORPI_HOST_QT 给。
# 两个架构都必须把 Qt 打进包——"装机时再去拉 Qt"在无外网的实验室环境里不可靠。
DEB_ARCH="$(dpkg-architecture -qDEB_HOST_ARCH 2>/dev/null || echo amd64)"
if [ "$DEB_ARCH" = "amd64" ] && [ -n "${ORPI_HOST_QT:-}" ] && [ -d "${ORPI_HOST_QT:-}" ]; then
    QT_SRC="$ORPI_HOST_QT"
elif [ -n "${QT_BUNDLE_SRC:-}" ] && [ -d "$QT_BUNDLE_SRC" ]; then
    QT_SRC="$QT_BUNDLE_SRC"
else
    QT_SRC="$(find "$QT_CACHE" -maxdepth 3 -type d -path '*/opt/qt653-arm64' 2>/dev/null | head -1 || true)"
    if [ -z "$QT_SRC" ]; then
        # 分卷在 Release 上，缺了就先拉（见 tools/fetch_artifacts.sh）
        install -d "$QT_CACHE"
        echo "解包 Qt 运行时（首次约 1 分钟）..."
        # 兼容两种分发形态：Release 上是分卷 .part00/.part01…，本地可能是单个 .tar.zst。
        # 以前只认分卷，手里有单文件时会去联网重下 13 个分卷，还读不到本地文件。
        QT_ARCHIVE_DIR="$SDKROOT/artifacts"
        if ls "$QT_ARCHIVE_DIR"/orpi-qt653-pi3.tar.zst.part00 >/dev/null 2>&1; then
            cat "$QT_ARCHIVE_DIR"/orpi-qt653-pi3.tar.zst.part* | zstd -d | tar -x -C "$QT_CACHE"
        elif [ -f "$QT_ARCHIVE_DIR/orpi-qt653-pi3.tar.zst" ]; then
            zstd -dc "$QT_ARCHIVE_DIR/orpi-qt653-pi3.tar.zst" | tar -x -C "$QT_CACHE"
        else
            "$ROOT/tools/fetch_artifacts.sh"
            cat "$QT_ARCHIVE_DIR"/orpi-qt653-pi3.tar.zst.part* | zstd -d | tar -x -C "$QT_CACHE"
        fi
        QT_SRC="$(find "$QT_CACHE" -maxdepth 3 -type d -path '*/opt/qt653-arm64' 2>/dev/null | head -1 || true)"
    fi
fi
[ -n "$QT_SRC" ] || { echo "Qt 运行时解包后找不到 opt/qt653-arm64" >&2; exit 1; }
cp -a "$QT_SRC" "$PKG$PREFIX/qt"
# 裁剪：源码/开发文件/工具链不进运行时包
rm -rf "$PKG$PREFIX/qt/include" "$PKG$PREFIX/qt/lib/cmake" "$PKG$PREFIX/qt/lib/pkgconfig" \
       "$PKG$PREFIX/qt/bin" "$PKG$PREFIX/qt/mkspecs" "$PKG$PREFIX/qt/lib/"*.a \
       "$PKG$PREFIX/qt/lib/"*.prl "$PKG$PREFIX/qt/doc"
# 完整安装前缀（amd64 用 /opt/Qt）里的构建工具一律不带，只留 WebEngine 子进程
if [ -d "$PKG$PREFIX/qt/libexec" ]; then
    find "$PKG$PREFIX/qt/libexec" -mindepth 1 -maxdepth 1 ! -name 'QtWebEngineProcess' -exec rm -rf {} + 2>/dev/null || true
fi
find "$PKG$PREFIX/qt" -name '*.debug' -delete 2>/dev/null || true

# 3.5) 完整 Qt 里带上但运行用不到、或依赖缺失的模块
rm -rf "$PKG$PREFIX/qt/qml/QtQuick3D" "$PKG$PREFIX/qt/qml/QtWayland" \
       "$PKG$PREFIX/qt/qml/Qt/test" "$PKG$PREFIX/qt/qml/QtTest" "$PKG$PREFIX/qt/qml/QtNfc" \
       "$PKG$PREFIX/qt/plugins/designer" \
       "$PKG$PREFIX/qt/plugins/platformthemes/libqgtk3.so" \
       "$PKG$PREFIX/qt/plugins/sqldrivers/libqsqlmysql.so" \
       "$PKG$PREFIX/qt/plugins/sqldrivers/libqsqlpsql.so" \
       "$PKG$PREFIX/qt/plugins/sqldrivers/libqsqlodbc.so"
find "$PKG$PREFIX/qt/lib" -maxdepth 1 \( -name 'libQt6Quick3D*' -o -name 'libQt6Designer*' \
       -o -name 'libQt6Help*' -o -name 'libQt6LanguageServer*' -o -name 'libQt6UiTools*' \
       -o -name 'libQt6Test*' -o -name 'libQt6QuickTest*' -o -name 'libQt6Nfc*' \) -delete 2>/dev/null || true

# 3.6) 仓库内置的开发依赖（OpenSSL/mbedTLS/SQLCipher 的 x86_64 副本）。
# arm64 由 Debian 12 系统包提供，依赖由 dpkg-shlibdeps 生成，不在这里搬运。
if [ "$MULTIARCH" = "x86_64-linux-gnu" ] && [ -d "$ROOT/third_party/deps/lib/x86_64-linux-gnu" ]; then
    for lib in "$ROOT"/third_party/deps/lib/x86_64-linux-gnu/libsqlcipher*.so* \
               "$ROOT"/third_party/deps/lib/x86_64-linux-gnu/libmbed*.so*; do
        [ -e "$lib" ] && cp -a "$lib" "$PKG$PREFIX/lib/orange-pi-terminal/"
    done
fi

# 4) RUNPATH 指向包内路径
#    bin/      → ../lib/orange-pi-terminal（私有库）+ qt/lib（自带 Qt）
#    lib/*.so  → 同目录 + qt/lib
#    libexec/  → ../../lib/orange-pi-terminal（私有库）+ qt/lib
# mt-hypervisor 也必须补 qt/lib，否则 GUI 包里的 daemon 找不到自带 Qt。
elf_fix() { file -b "$1" 2>/dev/null | grep -q '^ELF' && patchelf --set-rpath "$2" "$1" || true; }
for f in "$PKG$PREFIX"/bin/*; do [ -f "$f" ] && elf_fix "$f" "\$ORIGIN/../lib/orange-pi-terminal:$PREFIX/lib/orange-pi-terminal:$PREFIX/qt/lib"; done
for f in "$PKG$PREFIX"/lib/*.so*; do [ -f "$f" ] && [ ! -L "$f" ] && elf_fix "$f" "\$ORIGIN:$PREFIX/qt/lib"; done
for f in "$PKG$PREFIX"/libexec/orange-pi-terminal/module_worker \
         "$PKG$PREFIX"/libexec/orange-pi-terminal/net-policy-helper \
         "$PKG$PREFIX"/libexec/orange-pi-terminal/mt-hypervisor; do
    [ -f "$f" ] && elf_fix "$f" "\$ORIGIN/../../lib/orange-pi-terminal:\$ORIGIN/../../lib:$PREFIX/qt/lib"
done

# 5) FHS 文件：wrapper / systemd / polkit / desktop
# 只保留一个入口 wrapper，它 exec /opt 下的主程序。不再在 /usr 下叠可执行文件或
# /usr/libexec 兼容链接（旧的混合安装会让人误以为部署成功）。
install -m755 "$ROOT/pi_terminal/packaging/orange-pi-terminal.sh" "$PKG/usr/bin/orange-pi-terminal"

# 系统级单元：GUI、代理、worker 沙箱、egress、HyperVisor；wifi-failover 只装不启用。
for u in orange-pi-worker@.service orange-pi-net-proxy.service orpi-egress.service \
         mt-hypervisor.service mt-hypervisor.socket \
         orpi-wifi-failover.service orpi-wifi-failover.timer; do
    install -m644 "$ROOT/pi_terminal/packaging/$u" "$PKG/usr/lib/systemd/system/$u"
done
# 用户级单元：GUI 会话与 per-user file daemon。file-daemon 不再有系统级实例。
for u in pi-module-terminal.service orange-pi-file-daemon.service; do
    install -m644 "$ROOT/pi_terminal/packaging/$u" "$PKG/usr/lib/systemd/user/$u"
done
# HyperVisor 的 socket 组：由 systemd-sysusers 在 postinst 创建。
install -Dm644 "$ROOT/pi_terminal/packaging/mt-hypervisor.sysusers.conf" \
    "$PKG/usr/lib/sysusers.d/mt-hypervisor.conf"

install -m644 "$ROOT/pi_terminal/packaging/50-orpi-worker.rules" "$PKG/etc/polkit-1/rules.d/50-orpi-worker.rules"
install -m644 "$ROOT/pi_terminal/packaging/orange-pi-terminal.desktop" "$PKG/usr/share/applications/orange-pi-terminal.desktop"
# 应用图标：desktop 的 Icon=orange-pi-terminal 靠 hicolor 主题解析，
# 不装这里的话安装后桌面/应用列表会显示成默认空白图标。
for _orpi_size in 16 24 32 48 64 96 128 256 512; do
    install -D -m644 "$ROOT/resources/icons/png/pi-terminal-icon-${_orpi_size}.png" \
        "$PKG/usr/share/icons/hicolor/${_orpi_size}x${_orpi_size}/apps/orange-pi-terminal.png"
done
install -D -m644 "$ROOT/resources/icons/pi-terminal-icon.svg" \
    "$PKG/usr/share/icons/hicolor/scalable/apps/orange-pi-terminal.svg"
# 策略模板由 CMake 生成到 PREFIX/share/polkit-1/actions；polkit 只扫 /usr/share。
if [ -d "$PKG$PREFIX/share/polkit-1/actions" ]; then
    cp -a "$PKG$PREFIX/share/polkit-1/actions/." "$PKG/usr/share/polkit-1/actions/"
    rm -rf "$PKG$PREFIX/share/polkit-1"
fi

# 5.4) 安装进来的第三方源码只留运行时资产，去掉 CI/版本控制文件
find "$PKG$PREFIX/share/orange-pi-terminal/source" -name '.github' -type d -prune -exec rm -rf {} + 2>/dev/null || true
find "$PKG$PREFIX/share/orange-pi-terminal" \( -name '.gitignore' -o -name '.gitattributes' -o -name '.gitmodules' \) -delete 2>/dev/null || true

# 5.5) 示例/测试模块不进运行时包（129/130/131 是 test_devices），但模块根目录必须存在。
if [ -d "$PKG$PREFIX/lib/orange-pi-terminal/modules" ]; then
    for m in 129 130 131; do rm -rf "$PKG$PREFIX/lib/orange-pi-terminal/modules/$m"; done
fi
install -d -m 0755 "$PKG$PREFIX/lib/orange-pi-terminal/modules"

# 5.6) lintian overrides 随包走（dh_lintian 在我们跳过 dh_install 后不会自动装）
install -d "$PKG/usr/share/lintian/overrides"
install -m644 "$ROOT/debian/orange-pi-terminal.lintian-overrides" "$PKG/usr/share/lintian/overrides/orange-pi-terminal"

# 5.9) headless 包：独立前缀 /opt/orange-pi-headless，不与 GUI 包共享路径。
# 只放 mtcli + headless 运行时；mt-hypervisor 与其单元留在 GUI 包（stage 不移动）。
HEADLESS="$ROOT/debian/orange-pi-terminal-headless"
HB="$HEADLESS/opt/orange-pi-headless"
install -d "$HEADLESS/usr/bin" "$HB/bin" "$HB/lib" \
          "$HB/share/orange-pi-terminal/modules" "$HEADLESS/var/lib/orpi-demo" "$HEADLESS/etc/orpi-demo"
for f in "$PKG$PREFIX/bin/orange_pi_terminal_headless" "$PKG$PREFIX/bin/mtcli"; do
    [ -e "$f" ] && mv "$f" "$HB/bin/"
done
for f in "$PKG$PREFIX"/lib/orange-pi-terminal/*; do
    [ -e "$f" ] && cp -a "$f" "$HB/lib/"
done
cp -a "$PKG$PREFIX/share/orange-pi-terminal/modules" "$HB/share/orange-pi-terminal/" 2>/dev/null || true
cp -a "$PKG$PREFIX/share/orange-pi-terminal/models" "$HB/share/orange-pi-terminal/" 2>/dev/null || true
cp -a "$PKG$PREFIX/qt" "$HB/qt"
for f in "$HB"/bin/*; do
    [ -f "$f" ] && elf_fix "$f" "\$ORIGIN/../lib:\$ORIGIN/../qt/lib"
done
for f in "$HB"/lib/*.so*; do
    [ -f "$f" ] && [ ! -L "$f" ] && elf_fix "$f" "\$ORIGIN:\$ORIGIN/../qt/lib"
done
cat > "$HEADLESS/usr/bin/mtcli" <<EOF
#!/bin/sh
export QT_PLUGIN_PATH=/opt/orange-pi-headless/qt/plugins
export LD_LIBRARY_PATH=/opt/orange-pi-headless/lib:/opt/orange-pi-headless/qt/lib\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}
exec /opt/orange-pi-headless/bin/mtcli "\$@"
EOF
chmod 755 "$HEADLESS/usr/bin/mtcli"
# headless 包不再安装 mt-hypervisor 及其单元，避免与 GUI 包冲突。

# 6) 清掉空目录，避免 dh 报 uninstalled；模块根目录即使暂时为空也保留，
# 与 worker 的 ReadOnlyPaths、宿主默认模块根一致。
find "$PKG$PREFIX" -type d -empty -delete 2>/dev/null || true
install -d -m 0755 "$PKG$PREFIX/lib/orange-pi-terminal/modules"
echo "stage 完成：$(du -sh "$PKG" | cut -f1) 运行时 / $(du -sh "$DEV" | cut -f1) dev"
