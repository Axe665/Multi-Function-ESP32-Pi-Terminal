#!/usr/bin/env bash
# mtcli 冒烟测试：不依赖 daemon，覆盖版本/帮助/用户列表/JSON/退出码。
set -euo pipefail

MTCLI="${1:?usage: smoke.sh <mtcli-binary>}"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

"$MTCLI" --version | grep -q "mtcli"
"$MTCLI" --help | grep -q "system"
"$MTCLI" --help | grep -q "module"

cfg="$tmp/cfg/ModularTerminal/OrangePiTerminal"
mkdir -p "$cfg"
cat > "$cfg/users.json" <<'JSON'
{"schema":"p0-users-v1","users":[{"user_id":"u1","display_name":"测试用户","admin":true,"disabled":false}]}
JSON

XDG_CONFIG_HOME="$tmp/cfg" "$MTCLI" user list | grep -q "u1"
XDG_CONFIG_HOME="$tmp/cfg" "$MTCLI" --json user list | grep -q '"u1"'

# daemon 不在时，system status 必须返回 4（不是 0/1）
set +e
"$MTCLI" system status >/dev/null 2>&1
rc=$?
set -e
if [ "$rc" -ne 4 ]; then
    echo "expected exit 4 when daemon is down, got $rc" >&2
    exit 1
fi

echo "mtcli smoke: PASS"
