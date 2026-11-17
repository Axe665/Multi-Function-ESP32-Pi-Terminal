#!/usr/bin/env bash
# 打包一份可分发的本机成品：~/orpi-builds/<时间戳>-<短 commit>/
#
# 每轮任务收尾都跑这个，用户拿到目录直接运行，不依赖构建目录。
# 目录结构必须与二进制的 RUNPATH 对齐（$ORIGIN/lib/orange-pi-terminal），
# 否则换台机器/换个目录就报 "error while loading shared libraries"。
#
# 用法：
#   ./build_scripts/package_build.sh              # x86_64 成品
#   ./build_scripts/package_build.sh --pi         # 额外打 aarch64 包（需要交叉工具链）
#
# 构建目录默认 pi_terminal/build-x86（现役），可用 ORPI_BUILD_DIR 覆盖。
set -euo pipefail

# 一律先回到仓库根再算相对路径。原实现只 cd 到 build_scripts/，
# 导致 `--build build`、`cp -a pi_terminal/qml` 全部相对 build_scripts/ 解析，
# set -e 下第 19 行就失败（F-03）。
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

BUILD="${ORPI_BUILD_DIR:-$ROOT/pi_terminal/build-x86}"
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    echo "找不到构建目录：$BUILD" >&2
    echo "先编译，或用 ORPI_BUILD_DIR=/path/to/build 指定（现役产物在 pi_terminal/build-x86）" >&2
    exit 1
fi

want_pi=0
[[ "${1:-}" == "--pi" ]] && want_pi=1

echo "== 构建 x86_64 =="
cmake --build "$BUILD" -j8

tag="$(date +%Y%m%d-%H%M)-$(git rev-parse --short HEAD)"
dest="$HOME/orpi-builds/$tag"
# rm -rf 前断言目标落在 $HOME/orpi-builds/ 下，防止变量为空/被改后误删（F-16）。
case "$dest" in
    "$HOME/orpi-builds/"?*) ;;
    *)
        echo "拒绝删除非法路径：$dest（应在 $HOME/orpi-builds/ 下）" >&2
        exit 1
        ;;
esac
rm -rf "$dest"
mkdir -p "$dest/lib/orange-pi-terminal"

install -m 755 "$BUILD/orange_pi_terminal" "$dest/"
[[ -f "$BUILD/network_proxy" ]] && install -m 755 "$BUILD/network_proxy" "$dest/"
[[ -f "$BUILD/terminal_kdf_worker" ]] && install -m 755 "$BUILD/terminal_kdf_worker" "$dest/"
cp -a "$BUILD/lib/orange-pi-terminal/." "$dest/lib/orange-pi-terminal/"
# QML 源随包带一份：排查界面问题时不必回头找源码树。
cp -a "$ROOT/pi_terminal/qml" "$dest/qml"

cat > "$dest/BUILD.txt" <<EOF
commit:   $(git rev-parse HEAD)
date:     $(date -Iseconds)
platform: linux-x86_64 (Qt 6.5.3 SDK)
run:      cd "$dest" && ./orange_pi_terminal --window-size 1024x600
EOF

if [[ $want_pi -eq 1 ]]; then
    echo "== 构建 aarch64 =="
    if [[ ! -f "${PI_TOOLCHAIN:-$HOME/pi-cross/toolchain-pi642.cmake}" ]]; then
        echo "跳过：找不到交叉工具链（${PI_TOOLCHAIN:-$HOME/pi-cross/toolchain-pi642.cmake}）" >&2
        echo "      /tmp 会被清理，工具链不要放那里。" >&2
    else
        PI_BUILD="$ROOT/pi_terminal/build-pi"
        # 生产包必须关掉 BUILD_TESTING：net-policy-helper 的 --policy
        # （任意路径写入）只在测试构建里启用，见 CMakeLists.txt 里
        # PI_NET_POLICY_HELPER_ALLOW_POLICY_PATH 的定义条件。
        cmake -S "$ROOT/pi_terminal" -B "$PI_BUILD" -DBUILD_TESTING=OFF >/dev/null
        cmake --build "$PI_BUILD" -j8 --target orange_pi_terminal module_worker network_proxy terminal_kdf_worker
        pi_dest="$dest/pi-aarch64"
        mkdir -p "$pi_dest/lib/orange-pi-terminal"
        install -m 755 "$PI_BUILD/orange_pi_terminal" "$pi_dest/"
        [[ -f "$PI_BUILD/network_proxy" ]] && install -m 755 "$PI_BUILD/network_proxy" "$pi_dest/"
        [[ -f "$PI_BUILD/terminal_kdf_worker" ]] && install -m 755 "$PI_BUILD/terminal_kdf_worker" "$pi_dest/"
        [[ -f "$PI_BUILD/module_worker" ]] && install -m 755 "$PI_BUILD/module_worker" "$pi_dest/"
        cp -a "$PI_BUILD/lib/orange-pi-terminal/." "$pi_dest/lib/orange-pi-terminal/" 2>/dev/null || true
        cp -a "$ROOT/pi_terminal/qml" "$pi_dest/qml"
        echo "Pi 包：$pi_dest"
    fi
fi

echo
echo "成品：$dest"
du -sh "$dest" | cut -f1
