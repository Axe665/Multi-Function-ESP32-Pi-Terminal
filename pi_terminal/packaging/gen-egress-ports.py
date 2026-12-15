#!/usr/bin/env python3
"""从部署配置里抽取「私网 TCP 端口」，写到 /etc/orange-pi-terminal/egress-tcp-ports。

端口来源（全部是部署时确定的、运行期不会再变的）：
  · product.json 里每个模块 profile 的 port（如 4580）
  · 边端点 URL 的端口（https://host:port）
新增模块或换边地址后，重跑部署即可，不用再改 net-egress.sh。
"""
import json, re, sys
from pathlib import Path

if len(sys.argv) < 2:
    print("用法: orpi-gen-egress-ports.py <product.json> [输出文件]", file=sys.stderr)
    raise SystemExit(2)
cfg = Path(sys.argv[1])
ports = set()
try:
    data = json.loads(cfg.read_text())
except Exception as exc:
    print(f"read {cfg} failed: {exc}", file=sys.stderr)
    data = {}
for profile in (data.get("modules") or {}).values():
    try:
        p = int(profile.get("port") or 0)
    except Exception:
        p = 0
    if 0 < p < 65536:
        ports.add(p)
    for key in ("address", "url", "package_url"):
        url = str(profile.get(key) or "")
        m = re.search(r":(\d{1,5})(?:/|$)", url)
        if m and 0 < int(m.group(1)) < 65536:
            ports.add(int(m.group(1)))
out = Path(sys.argv[2] if len(sys.argv) > 2 else "/etc/orange-pi-terminal/egress-tcp-ports")
print(",".join(str(p) for p in sorted(ports)))
if len(sys.argv) > 2:
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(str(p) for p in sorted(ports)) + "\n")
