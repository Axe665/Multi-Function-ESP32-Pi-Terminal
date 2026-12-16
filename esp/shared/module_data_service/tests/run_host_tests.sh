#!/usr/bin/env bash
# 固件 BLE 协议离线单测：主机 gcc 编译 module_data_ble.c / module_data_ble_auth.c。
# 依赖：gcc、openssl 头与库（libssl-dev）、mbedtls 3 主机头与库。
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMPONENT="$(cd "$HERE/.." && pwd)"
OUT="${TMPDIR:-/tmp}/orpi-module-data-ble-test-$$"
trap 'rm -f "$OUT" "$OUT.bin"' EXIT

MBEDTLS_INCLUDE="${MBEDTLS_INCLUDE:-/usr/include/mbedtls3}"
MBEDTLS_LIBDIR="${MBEDTLS_LIBDIR:-/usr/lib/mbedtls3}"
if [[ ! -f "$MBEDTLS_INCLUDE/mbedtls/md.h" ]]; then
  echo "缺少 mbedtls 主机头：$MBEDTLS_INCLUDE/mbedtls/md.h（可用 MBEDTLS_INCLUDE 指定）" >&2
  exit 2
fi

gcc -std=c11 -Wall -Wextra -Werror -O1 \
  -I"$COMPONENT/include" -I"$MBEDTLS_INCLUDE" \
  "$HERE/test_module_data_ble.c" \
  "$COMPONENT/module_data_ble.c" \
  "$COMPONENT/module_data_ble_auth.c" \
  -L"$MBEDTLS_LIBDIR" -lmbedcrypto -lcrypto \
  -o "$OUT"
"$OUT"
