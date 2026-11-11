#!/usr/bin/env bash
# 生成问题数据并断言 HV 侧链路：血压假数据 → HV record → FeatureStore。
# 用法：bash tools/sim/issue_records.sh [rounds]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${BUILD:-$ROOT/pi_terminal/build}"
[ -x "$BUILD/orange_pi_terminal_headless" ] || BUILD="$ROOT/../.orpi-test-build"
ROUNDS="${1:-3}"
DATA="$(mktemp -d)"
trap 'rm -rf "$DATA"' EXIT

"$BUILD/orange_pi_terminal_headless" --data-root "$DATA" --users 1 --interval 1 --rounds "$ROUNDS" \
    2>&1 | grep -E "mock blood_pressure forwarded|hypervisor status=ready" | tail -6

python3 - <<'PY'
import socket, struct, json
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect("/run/mt-hypervisor/hypervisor.sock")
b = json.dumps({"schema":"orpi.hv.ipc.v1","id":"check","method":"health","params":{}}).encode()
s.sendall(struct.pack("<I", len(b)) + b)
n = struct.unpack("<I", s.recv(4))[0]
buf = b""
while len(buf) < n: buf += s.recv(n - len(buf))
r = json.loads(buf)["result"]
print("series:", r.get("series"), "advice:", r["analytics"]["advice"])
PY
