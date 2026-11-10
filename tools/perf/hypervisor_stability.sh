#!/usr/bin/env bash
# 方案 §11.1 稳定性验收：采样 mt-hypervisor RSS，判定 72h 内存增长 <5%。
#
# 用法：
#   tools/perf/hypervisor_stability.sh [小时数=72] [采样间隔秒=300] [pid]
#   # pid 缺省时自动找 mt-hypervisor
# 输出：CSV（时间, RSS KB, 线程数）到 stdout；结论写 stderr。
set -euo pipefail

HOURS="${1:-72}"
INTERVAL="${2:-300}"
PID="${3:-}"
# ORPI_STABILITY_SECONDS 可直接指定总时长（冒烟用），否则按小时换算。
DURATION="${ORPI_STABILITY_SECONDS:-$((HOURS * 3600))}"
END=$((SECONDS + DURATION))
OUT="${ORPI_STABILITY_OUT:-/tmp/hypervisor-stability.csv}"

if [ -z "$PID" ]; then
    PID="$(pgrep -x mt-hypervisor | head -1 || true)"
fi
if [ -z "$PID" ] || [ ! -d "/proc/$PID" ]; then
    echo "找不到 mt-hypervisor 进程（传 pid 或用 systemctl 启动 daemon）" >&2
    exit 2
fi

first=""
last=""
printf 'ts,rss_kb,threads\n' > "$OUT"
while [ "$SECONDS" -lt "$END" ]; do
    rss="$(awk '/VmRSS/{print $2}' "/proc/$PID/status" 2>/dev/null || true)"
    threads="$(awk '/Threads/{print $2}' "/proc/$PID/status" 2>/dev/null || true)"
    if [ -n "$rss" ]; then
        [ -z "$first" ] && first="$rss"
        last="$rss"
        printf '%s,%s,%s\n' "$(date -u +%FT%TZ)" "$rss" "${threads:-0}" >> "$OUT"
    fi
    sleep "$INTERVAL"
done

if [ -z "$first" ] || [ "$first" -eq 0 ]; then
    echo "采样失败：没有拿到 RSS" >&2
    exit 3
fi
growth=$(( (last - first) * 100 / first ))
echo "first=${first}KB last=${last}KB growth=${growth}% (阈值 5%) 明细=$OUT" >&2
if [ "$growth" -gt 5 ]; then
    echo "FAIL: 内存增长超过 5%" >&2
    exit 1
fi
echo "PASS: 内存增长 ${growth}% <= 5%" >&2
