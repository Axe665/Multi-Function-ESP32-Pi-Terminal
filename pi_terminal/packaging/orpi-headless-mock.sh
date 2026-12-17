#!/bin/sh
# 无头终端（A64-DB-2G / Rock64）启动包装：先起 mock_bridge_multi 的 PTY，
# 再用同一个 PTY 拉起 orange_pi_terminal_headless。
#
# 方案 §13.1：无头机只跑数据链路（不加载 QML），桥板由 mock_bridge_multi 顶替。
# 两个进程必须同生共死：headless 退出后这里负责收掉 mock 进程（systemd 的
# cgroup 也会兜底，但手动运行时不能留孤儿）。
set -eu

RUN_DIR="${ORPI_HEADLESS_RUN_DIR:-/run/orpi-headless}"
PYTHON="${ORPI_HEADLESS_PYTHON:-python3}"
TOOLS="${ORPI_HEADLESS_TOOLS:-/opt/orange-pi-terminal/lib/orange-pi-terminal/tools}"
DATA_ROOT="${ORPI_HEADLESS_DATA_ROOT:-/var/lib/orange-pi-terminal/headless}"
PTY_FILE="$RUN_DIR/bridge.pty"

mkdir -p "$RUN_DIR"
rm -f "$PTY_FILE"

if [ -n "${ORPI_HEADLESS_MODULES:-}" ]; then
    "$PYTHON" "$TOOLS/orpi-headless-mock-bridge.py" \
        --pty-file "$PTY_FILE" --slots "$ORPI_HEADLESS_MODULES" &
else
    "$PYTHON" "$TOOLS/orpi-headless-mock-bridge.py" --pty-file "$PTY_FILE" &
fi
MOCK_PID=$!
trap 'kill "$MOCK_PID" 2>/dev/null || true' EXIT INT TERM

# 等 PTY 路径文件就绪（最多 10 s）。写文件是 rename 原子的。
i=0
while [ ! -s "$PTY_FILE" ] && [ "$i" -lt 100 ]; do
    sleep 0.1
    i=$((i + 1))
done
if [ ! -s "$PTY_FILE" ]; then
    echo "mock_bridge_multi: PTY 未就绪（$PTY_FILE），退出" >&2
    exit 1
fi

set +e
/opt/orange-pi-terminal/bin/orange_pi_terminal_headless \
    --data-root "$DATA_ROOT" \
    --bridge-device "$(cat "$PTY_FILE")" \
    "$@"
status=$?
set -e

kill "$MOCK_PID" 2>/dev/null || true
wait "$MOCK_PID" 2>/dev/null || true
trap - EXIT INT TERM
exit "$status"
