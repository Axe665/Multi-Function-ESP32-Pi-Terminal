#!/usr/bin/env bash
# 通用传输运行时纯逻辑主机单测：mode 映射、module-transport-v1 上报、
# 内嵌包读取器。需要主机 gcc、libcjson 头与库（libcjson-dev）。
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMPONENT="$(cd "$HERE/.." && pwd)"
OUTDIR="$(mktemp -d "${TMPDIR:-/tmp}/orpi-module-transport-runtime-test-XXXXXX")"
trap 'rm -rf "$OUTDIR"' EXIT

CJSON_CFLAGS="${CJSON_CFLAGS:-}"
if [[ -z "$CJSON_CFLAGS" && -f /usr/include/cjson/cJSON.h ]]; then
  CJSON_CFLAGS="-I/usr/include/cjson"
fi
if [[ -z "$CJSON_CFLAGS" && -f /usr/include/cJSON.h ]]; then
  CJSON_CFLAGS="-I/usr/include"
fi

CFLAGS=(-std=c11 -Wall -Wextra -Werror -O1 --coverage -I"$COMPONENT/include")
if [[ -n "$CJSON_CFLAGS" ]]; then
  # shellcheck disable=SC2206
  CFLAGS+=($CJSON_CFLAGS)
fi
SOURCES=(module_transport_report module_transport_mode module_transport_package)
for source in "${SOURCES[@]}"; do
  gcc "${CFLAGS[@]}" -c "$COMPONENT/$source.c" -o "$OUTDIR/$source.o"
done
gcc "${CFLAGS[@]}" -c "$HERE/test_module_transport_report.c" -o "$OUTDIR/test.o"
gcc --coverage "$OUTDIR"/*.o -lcjson -o "$OUTDIR/test_module_transport_report"
(cd "$OUTDIR" && ./test_module_transport_report)

if command -v gcov >/dev/null 2>&1; then
  echo "--- host line coverage (module_transport_{report,mode,package}.c) ---"
  (cd "$OUTDIR" && LC_ALL=C gcov -b -c \
      module_transport_report.gcno module_transport_mode.gcno module_transport_package.gcno \
      2>/dev/null | grep -E '^(File |Lines executed:)')
fi
