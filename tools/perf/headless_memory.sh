#!/usr/bin/env bash
# 方案 §11.2：headless 单进程内存（A64/Rock64）预算 <180 MiB。
# 用法：tools/perf/headless_memory.sh <orange_pi_terminal_headless> [users]
set -euo pipefail
BIN="${1:?usage: headless_memory.sh <headless-binary> [users]}"
USERS="${2:-10}"
ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT
OUT="$("$BIN" --data-root "$ROOT" --users "$USERS" --interval 1 --rounds 1 --pin 246810 2>&1)"
printf '%s\n' "$OUT" | tail -4
RSS="$(printf '%s\n' "$OUT" | sed -n 's/.*rss_kb=\([0-9]*\).*/\1/p' | tail -1)"
if [ -z "$RSS" ]; then
    echo "no rss_kb output from headless" >&2
    exit 2
fi
echo "headless RSS: ${RSS} KiB"
if [ "$RSS" -ge 184320 ]; then
    echo "over 180 MiB budget" >&2
    exit 1
fi
# 方案 §11.2/§5.10：不仅看内存，还要每个用户都真的注入过数据
# （否则登录被 RATE_LIMITED 时脚本也会 PASS）。
RECORDS="$(printf '%s\n' "$OUT" | grep -c "mock 1Hz forwarded" || true)"
if [ "${RECORDS:-0}" -lt "$USERS" ]; then
    echo "only $RECORDS users forwarded mock data (expected $USERS)" >&2
    exit 1
fi
echo "mock forwarded users: $RECORDS"
