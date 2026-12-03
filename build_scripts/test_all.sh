#!/usr/bin/env bash
# 全量 CTest 一键入口：配置（首次）→ 构建全部目标 → xvfb 下跑全部用例。
#
# 用法：
#   bash build_scripts/test_all.sh                     # 默认 Qt=/opt/Qt/6.5.3/gcc_64
#   OPI_QT_PREFIX=/usr bash build_scripts/test_all.sh  # 系统 Qt（必须 >= 6.5.0；6.4.x 已不支持）
#   ORPI_TEST_BUILD=/path/build bash build_scripts/test_all.sh
#
# 前置：jsonschema（contracts_schema 用）、xvfb、cmake/ninja。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${ORPI_TEST_BUILD:-$ROOT/../.orpi-test-build}"
QT_PREFIX="${OPI_QT_PREFIX:-/opt/Qt/6.5.3/gcc_64}"
JOBS="${ORPI_TEST_JOBS:-$(nproc)}"

command -v cmake >/dev/null || { echo "缺少 cmake" >&2; exit 2; }
command -v ninja >/dev/null || { echo "缺少 ninja" >&2; exit 2; }
command -v xvfb-run >/dev/null || { echo "缺少 xvfb-run（apt install xvfb）" >&2; exit 2; }
[ -d "$QT_PREFIX" ] || { echo "Qt 前缀不存在：$QT_PREFIX（用 OPI_QT_PREFIX 覆盖）" >&2; exit 2; }

if ! python3 -c 'import jsonschema' 2>/dev/null; then
    cat >&2 <<'EOF'
缺少 Python 包 jsonschema（contracts_schema 需要）：
  python3 -m pip install --user -r pi_terminal/tools/requirements.txt
  # Ubuntu 24.04 若遇 PEP 668，可加 --break-system-packages
EOF
    exit 2
fi

export LD_LIBRARY_PATH="$QT_PREFIX/lib:$BUILD/lib:$BUILD/lib/orange-pi-terminal:${LD_LIBRARY_PATH:-}"

if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    echo "配置构建目录 $BUILD"
    cmake -S "$ROOT/pi_terminal" -B "$BUILD" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=ON \
        -DCMAKE_PREFIX_PATH="$QT_PREFIX"
fi

echo "构建全部目标（-j$JOBS）"
ninja -C "$BUILD" -j"$JOBS"

# 分两段跑，避免「重复到通过」变成掩盖真实失败的温床：
#   · 非 UI 用例严格跑一次，失败就是失败；
#   · 只有两个 UI 布局审计允许一次重试，原意是吸收 xvfb 下的触摸/动画时序抖动
#     （docs/devdocs/63-p0-hardening-2026-11-10.md §5）。
#     注意（2026-12-04）：当前失败原因是确定性的软键盘断言
#     （`Focusing a page input did not raise the on-screen keyboard`），重试不会变绿；
#     这里保留 --repeat 只是历史行为，不要把它当成「重试可过」的证据。
UI_AUDIT_TESTS="ui_responsive_touch|ui_highdpi_touch"

echo "全量 CTest（xvfb，非 UI 用例严格跑一次）"
xvfb-run -a -s "-screen 0 2200x1800x24" \
    ctest --test-dir "$BUILD" -j"${ORPI_TEST_PARALLEL:-4}" --timeout 600 \
          --output-on-failure -E "$UI_AUDIT_TESTS"

echo "UI 布局审计（已知时序抖动，允许一次重试）"
xvfb-run -a -s "-screen 0 2200x1800x24" \
    ctest --test-dir "$BUILD" -j1 --timeout 600 \
          --repeat until-pass:2 --output-on-failure -R "$UI_AUDIT_TESTS"
