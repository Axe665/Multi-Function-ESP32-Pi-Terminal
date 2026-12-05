# 部署批次执行清单（2026-11-10）

> 端侧代码与自动化验收已完成（见 84）。本清单只覆盖需要真机/边侧/时间窗口的步骤。

## 1. 三台真机

| 设备 | 角色 | 备注 |
|---|---|---|
| Pi 3B 1GB | 带屏（1024×600 触摸） | 性能预算基线 |
| Pine64 A64-DB-2G | 无头 | `orange_pi_terminal_headless` |
| Rock64 RK3328 | 无头 | 同上 |

每台：

```sh
git clone <repo> && cd Multi-Function-ESP32-Pi-Terminal
./build_scripts/check_deps.sh
cd pi_terminal && source scripts/env.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build --parallel 4
cd .. && sudo ./build_scripts/deploy_pi.sh pi_terminal/build
./build_scripts/verify_install.sh          # 必须全绿
```

HyperVisor（deploy_pi.sh 已调用 `install-hypervisord-system.sh`）：

```sh
sudo systemctl enable --now mt-hypervisor.socket   # 旧 hypervisord.* 由脚本迁移删除
ls -l /run/mt-hypervisor/hypervisor.sock           # 0660 root:orpi-hypervisor
# 退出并重新登录，使 orpi-hypervisor 组生效
```

健康检查（普通用户）：

```sh
python3 - <<'PY'
import json,socket,struct,uuid
s=socket.socket(socket.AF_UNIX,socket.SOCK_STREAM); s.connect("/run/mt-hypervisor/hypervisor.sock")
b=json.dumps({"schema":"orpi.hv.ipc.v1","id":str(uuid.uuid4()),"method":"health","params":{}}).encode()
s.sendall(struct.pack("<I",len(b))+b); n=struct.unpack("<I",s.recv(4))[0]; buf=b""
while len(buf)<n: buf+=s.recv(n-len(buf))
print(json.loads(buf)["result"]["status"])
PY
```

## 2. 无头 10 用户

```sh
sudo -u <terminal-user> orange_pi_terminal_headless \
  --data-root /var/lib/orange-pi-terminal/headless \
  --users 10 --interval 30 --pin <PIN> --rounds 1
```

确认：

```sh
ls /var/lib/orange-pi-terminal/headless/users/*/data.db | wc -l   # 10
```

## 3. 72 h 稳定性

```sh
ORPI_STABILITY_OUT=/var/log/orpi-stability.csv \
  tools/perf/hypervisor_stability.sh 72 300
# 带屏/无头各跑一台；增长 >5% 返回 1
```

同时采集：

```sh
# 5 min 批次到达（outbox JSONL 行数）
sudo wc -l /var/lib/orpi-hypervisor/outbox.jsonl
# 数据质量
sudo cat /var/lib/orpi-hypervisor/outbox.jsonl > /tmp/outbox.jsonl
tools/perf/quality_check.py /tmp/outbox.jsonl
```

## 4. 边侧（外部团队）

- mDNS：边侧发布 `_orpi-edge._tcp`，TXT `ca=<sha256>`；
  端侧 `ORANGE_PI_EDGE_CA_FINGERPRINT` 预置同一指纹；
- mTLS：边侧签发客户端证书；端侧用 `ORANGE_PI_L1OUT_CA/CERT/KEY`
  （user-side）与 `--mqtt-ca/cert/key`（server-side）；
- 配对码/吊销：边侧批次实现；端侧只校验 CA 指纹与证书。

## 5. 验收命令汇总

```sh
bash build_scripts/test_all.sh                 # 89/89
tools/contracts/check_contracts.py --check
tools/perf/quality_check.py contracts/examples/telemetry.blood-pressure.json
systemctl is-active hypervisord.socket
```

## 6. 已知 flaky

- `ui_responsive_touch` / `ui_highdpi_touch`：软件渲染下偶发
  （`swipe did not move carousel`、`overflowing toolbar button`、`card previews`），
  重试通过；同构建的另一项通常通过。不作为产品回归证据。
