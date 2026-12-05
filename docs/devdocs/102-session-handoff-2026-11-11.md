# 会话交接（2026-11-11）：HyperVisor 端侧对齐 v2.2

> 跨会话交接书。读完这一份 + 第 9 节命令即可接续工作，不必回溯历史对话。
> 基线验证：2026-11-11 02:37 全量 CTest 90/90；02:40 安装验收全绿。

## 0. 30 秒速览

| 项 | 内容 |
|---|---|
| 项目 | Orange Pi 多功能终端（Qt 6 / C++17 / CMake+Ninja），端侧 + HyperVisor |
| 当前任务 | 按 `端边云技术方案-v2.2.docx` 做**端侧**全量对照：出清单 → 修 → 再对照 |
| 进度 | v5–v13 共九轮完成，端侧条目全部收口；代码基线 `dc4b6b3` |
| 基线 | CTest 90/90、`verify_install.sh` 全绿、本机 `mt-hypervisor` 服务 active |
| 下一步候选 | ① 三台真机 + 72 h 验收（§11.1）② 边侧联调 ③ 模型层 §4.3 ④ 第 v14 轮对照 |

## 1. 任务线：用户要什么、怎么算完成

用户的固定套路，四步循环：

1. **要清单**：「再次和技术文档全量对照一次，给我清单，只看端侧」
   → 逐段重读 docx，产出 `Pi-Terminal-HyperVisor-差距与对照-vN-YYYY-MM-DD.md`，
   写在 workspace 根目录（**不在仓库内**，避免污染 git）。
2. **要修复**：「修」「全做」「P0/P1/P2 全修完」
   → 逐项实现 + 测试 + `docs/devdocs/NN-*.md` + 本地提交。
3. **验证**：全量 CTest、部署、health、性能实测，把数字贴回对话。
4. **回到 1**：用户会再要求「全量对照一次」，进入下一轮。

范围红线（用户反复确认过）：**只看端侧**。边（§5）、云（§6）、模型层（§4.3）、
三台真机/72 h（§11.1）不在对照范围，清单里只能标"外部依赖/搁置"。

## 2. 当前基线（可复现）

### 2.1 仓库与环境

| 项 | 值 |
|---|---|
| 仓库 | `/home/yuanzingo/文档/deepseek-harness/default-workspace/Multi-Function-ESP32-Pi-Terminal` |
| 分支 / 代码基线 | `main` / `dc4b6b3`（`fix(security): 授权窗口关闭自动 checkpoint，保护 HV immutable 读`）；本文档是基线之后的 docs 提交 |
| 工作区 | 干净；本轮所有提交**仅保留在本地**，未 push（`origin` 指向 GitHub，按要求不推） |
| 开发机 | x86_64、Pop!_OS 24.04；目标机是 Orange Pi（aarch64，Qt 6.4.2 基线） |
| Qt | 开发用 `/opt/Qt/6.5.3/gcc_64`；`scripts/env.sh` 解析，最低 6.4.0 |
| 构建目录 | `/home/yuanzingo/文档/deepseek-harness/default-workspace/.orpi-test-build`（Ninja / Release / 在仓库外） |
| 技术文档 | `/home/yuanzingo/pr-work/orpi2/docs/architecture/端边云技术方案-v2.2.docx`（pandoc 转纯文本约 1,870 行） |

### 2.2 验证状态

- 全量 CTest：**90/90 通过**（2026-11-11 02:37 重跑，158 s）。其中 `hypervisor_test` 51 例、
  `user_database_test` 23 例、`mqtt_client_test` 8 例、`module_data_api_test` 15 例、
  `l1out_client_test` 10 例。
- 部署：`/usr/libexec/orange-pi-terminal/mt-hypervisor` 已安装（产物时间 02:32，对应当前
  HEAD `dc4b6b3`），`mt-hypervisor.service` active，
  socket `/run/mt-hypervisor/hypervisor.sock` 权限 `0660 root:mt-hypervisor`。
- `verify_install.sh`：2026-11-11 02:40 重跑，全部 `[ OK ]`（仅 nftables 项因非 root 跳过）。
- health 关键字段（2026-11-11 实测）：
  `status=ok`、`protocol=1`、`identity.kind=hmac16`、`hello_signature=required`、
  `group_analytics=false`、`storage.low=false`、`outbox_mqtt.keepalive_misses=0`、
  `outbox_mqtt.identity_mismatch=0`、`read_db.granted=true`。

### 2.3 性能基线（方案 §11.2）

| 指标 | 实测 | 预算 |
|---|---|---|
| record IPC | 69 µs | — |
| advice.req | 82 µs | — |
| record 批量 | 185 µs | — |
| 用户库写入 p95 | 0.5 ms（WAL+NORMAL） | < 5 ms |
| headless RSS（10 用户） | 25.5 MiB | < 180 MiB |

## 3. 代码地图

### 3.1 分层

| 层 | 目录 | 说明 |
|---|---|---|
| 宿主（GUI） | `pi_terminal/src/app/`、`pi_terminal/src/core/` | `TerminalApplication` 装配；`HypervisorClient` 是宿主侧 IPC 客户端 |
| daemon | `pi_terminal/src/hypervisor/` | `mt-hypervisor`：IPC、引擎、规则、聚合、outbox、MQTT |
| 存储 | `pi_terminal/src/security/` | `UserDatabase`、`SqlCipherStore`（SQLCipher 3.4.1） |
| 数据模型 | `pi_terminal/src/core/DataSchema.{h,cpp}`（`terminal_schema` 静态库） | `DataSchema`（v3）被宿主与 daemon 共用 |
| UI | `pi_terminal/qml/` | 隐私页、配对页、证书状态、演示横幅 |
| 契约 | `contracts/` | `wire/telemetry.v1.json`、`wire/advice.v1.json`、`SHA256SUMS` |
| 部署 | `pi_terminal/packaging/`、`build_scripts/` | systemd 单元、安装脚本、部署脚本 |
| 工具 | `tools/perf/`、`tools/contracts/` | 内存/稳定性脚本、契约校验 |

### 3.2 daemon 模块

| 文件 | 职责 |
|---|---|
| `main.cpp` | 参数解析：`--systemd-socket`、`--require-hello-sig`、`--rules`、`--outbox`、`--state-dir`、`--modules-dir`、`--mqtt-advice-topic`、`--mqtt-cert-pin` |
| `HypervisorServer.cpp` | UDS 监听、peer 校验、每连接会话 |
| `HypervisorIpc.cpp` | u32le 长度前缀 + JSON 帧；分片/重组；≤64 KiB 单帧 |
| `HypervisorEngine.cpp` | 方法分发：`hello/record/advise/advice.req/report.now/features.req/db.grant/privacy.set/privacy.delete/health`；隐私闸门、schema 复核、health |
| `HypervisorIdentity.cpp` | `device-salt`/`device-key`；`subject=HMAC-SHA256(salt,userId)[0:8]` → 16 hex；`certificateMatchesPin` |
| `ServerSideAggregator.cpp` | k≥5 抑制、窗口聚合、出端 `subjects[]` 16 hex、二次脱敏 |
| `RuleEngine.cpp` / `AdviceModel.cpp` / `FeatureStore.cpp` | 规则建议与特征、L3 建议 |
| `HypervisorAnalyticsStore.cpp` | `analytics.db`：WAL、三表、保留期（agg 90 d / L3 365 d / sent 30 d / unsent 7 d） |
| `HypervisorOutboxSender.cpp` | outbox.jsonl、QoS1、返回身份校验、建议落 L3 |
| `MqttClient.cpp` | 最小 MQTT 3.1.1：CONNECT/SUBSCRIBE/PUBLISH/PINGREQ，TLS1.3+mTLS、证书固定 |
| `HypervisorReadStore.cpp` | 只读直连用户库：`?immutable=1` + `busy_timeout=2000` |
| `HypervisorTextFilter.cpp` | 正则 + 词典脱敏（`ORPI_REDACT_DICT` 或 `/usr/share/orange-pi-terminal/redact-dict.txt`） |
| `HypervisorPaths.cpp` | 状态目录、导出目录、默认路径 |

### 3.3 宿主侧关键类

| 文件 | 职责 |
|---|---|
| `core/HypervisorClient.{h,cpp}` | hello、record、advice、`db.grant`（checkpoint + 关自动 checkpoint）、隐私下发、L1-out 状态/续期 |
| `core/L1OutClient.{h,cpp}` | L1-out 上报：`request_id`、5 min 节流、证书到期/固定/续期（`POST /v1/cert/renew`） |
| `core/ModuleAdviceApi.{h,cpp}` | `appAdvice` payload（`items+source`）、锁屏就绪、`windowMs` |
| `core/ModuleDataApi.{h,cpp}` | 模块 KV、按模块限流（`ORPI_RATE_WINDOW_MS`）、`STORAGE_LOW` |
| `core/EdgePairing.{h,cpp}` | 6 位配对码、10 min 窗口、5 次失败锁 10 min、一次性、设备指纹 |
| `core/EdgeDiscovery.{h,cpp}` | mDNS 边发现、CA 指纹信任根 |
| `core/PrivacySettings.{h,cpp}` | 个性化开关（默认开）、群组分析开关（默认关，daemon 侧闸门） |
| `core/DemoMode.{h,cpp}` | 演示模式与横幅 |
| `security/UserDatabase.{h,cpp}` | 用户库、`checkpoint()`、`setAutoCheckpoint()`、水位、旧表 30 天清理 |

## 4. 端侧能力矩阵（对照 v2.2）

| 条款 | 状态 | 关键实现 / 证据 |
|---|---|---|
| §0.1/§0.2 端侧形态 | ✅（三台/72 h 搁置） | 无头模式、双网切换、mDNS、隐私、演示、上报、NTP、备份、契约 |
| §1 七类数据通道 | ✅ | `DataSchema` v3、`kind`/`schema_version`、通用表、迁移 |
| §2.3 会话绑定 | ✅ | 数据按 `user_id` 绑定，切用户不串 |
| §3 模块平台 | ✅ | 8 KiB/64 条/按模块 100 条每秒、`kv_keys` 白名单、SDK/devkit 同步 |
| §4.1 IPC 与 hello | ✅ | 帧格式、分片、`hello` HMAC 签名（系统级 `--require-hello-sig`）、能力列表、退避 |
| §4.2 聚合与只读 DB | ✅ | k≥5、1 h 窗口、16 hex、`db.grant` 短时密钥、`immutable=1` 只读直连、7 天补读 |
| §4.4 DB/File 边界 | ✅ | `FileApiBroker` 24 h 导出授权；模块只读目录 |
| §4.5 建议通道 | ✅ | `advice.req`、`request_id` 校验、锁屏不弹、`generated_at`、`origin=rule` |
| §4.6 出端 | ✅ | outbox、QoS1、返回身份校验、`subjects[]` 16 hex、二次脱敏、MQTT keepalive |
| §4.7 网络 | ✅ | 34007、拒绝代理公网地址、mDNS、CA/证书固定、WiFi 断线切有线 |
| §4.8 失败模式 | ✅ | 库损坏、磁盘水位、补传、时钟跳变、WiFi 切换、静态兜底 |
| §8.1–§8.5 隐私/合规 | ✅ | 三档保留、脱敏、个性化阻断出端、演示数据、威胁对策 |
| §11.1 端侧验收 | 🟡 | 无头 10 用户已测；到达率等需真机 |
| §11.2 性能 | ✅ | 见 2.3 表 |
| §11.4 匿名性 | 🟡 | 64-bit 满足；k 分布/补传统计需真机 |
| §4.3 模型层 | ⏸️ 搁置 | 端侧只保留规则路径（`origin=rule`），ONNX 推理未接入 |

## 5. 九轮对照历史（v5 → v13）

| 轮次 | 清单发现（摘要） | 修复 | 提交 | 文档 |
|---|---|---|---|---|
| v5 | subject 8 hex→16 hex、出端 16 hex、appAdvice 形态、L3 保留、outbox 过期 | 契约 draft.5、聚合口径、建议 payload | `8dfb5e2`、`45ef249`、`ccf283f` | `90`、`91` |
| v6 | schema 复核、kv 白名单、配对码、证书告警、headless 拆 QtQuick | `--modules-dir`、`KV_UNDECLARED`、配对状态机、`terminal_core_base` | `b295729` | `92` |
| v7 | record 拒绝可见、配对闭环、旧表 30 天、词典脱敏、schema 独立库 | 失败上报 `PARTIAL_RECORDS`、`pairedEndpoint()`、`terminal_schema` | `be370a8` | `93` |
| v8 | record kind/version、advice `request_id`、磁盘水位 | 真实 kind、UUID 校验、`STORAGE_LOW` + `health.storage` | `c182e2a`、`42e69a6` | `94`、`95` |
| v9 | hello.server/capabilities、限流粒度、续期/订阅占位 | `mt-hypervisor`、按模块限流、SUBSCRIBE | `dde74f1`、`8434566` | `96`、`97` |
| v10 | 续期结果生效、自动续期、返回身份校验 | `.renewed` 内存生效、到期 ≤30 d 自动续期、`identity_mismatch` | `4f2cd26` | `98` |
| v11 | MQTT keepalive、证书固定、WAL 存储评估 | PINGREQ/PINGRESP、`--mqtt-cert-pin`、WAL+NORMAL（p95 10.2 ms→0.5 ms） | `809c6ac` | `99` |
| v12 | WAL 与只读 bind mount 不兼容 | `db.grant` 前 `checkpoint(TRUNCATE)`、HV `immutable=1` | `9813120` | `100` |
| v13 | 授权窗口内自动 checkpoint 破坏 immutable 读 | `setAutoCheckpoint(false)` + 手动 TRUNCATE | `dc4b6b3` | `101` |

清单文件在 workspace 根：`Pi-Terminal-HyperVisor-差距与对照-v5…v13-2026-11-1*.md`
（v2–v4 那几轮叫「差距与清单」）。

## 6. 关键契约与设计决策

### 6.1 IPC

- 帧：`u32le` 长度 + JSON；单帧 ≤ 64 KiB，更大的走分片（≤32 片、总计 ≤1 MiB）。
- schema 固定 `orpi.hv.ipc.v1`，`protocol=1`。
- 方法：`hello`、`record`、`advise`/`advice.req`、`report.now`、
  `features.req`、`db.grant`、`privacy.set`、`privacy.delete`、`health`。
- `health` 不需要先 hello；其余方法需要已绑定会话（`db.grant` 还要求短时密钥）。

### 6.2 身份与假名

- `device_key = HMAC-SHA256(device_salt, "orpi-hv-device-key-v1")`。
- hello 签名：`sig = HMAC-SHA256(device_key, "session|uid|exp")`，十六进制。
- 假名：`subject = HMAC-SHA256(device_salt, userId)[0:8]` → **16 hex（64-bit）**；
  出端 `subjects[]` 取前 16 hex。
- 状态目录 `/var/lib/orange-pi-terminal/{device-salt,device-key,analytics.db,outbox.jsonl,audit.jsonl}`。

### 6.3 遥测契约

- `contracts/wire/telemetry.v1.json`，版本 `1.0.0-draft.5`（不兼容变更：`subjects` 16 hex）。
- 校验：`python3 tools/contracts/check_contracts.py --check`。

### 6.4 隐私三开关

- 个性化建议：默认**开**（关掉则个性化建议不出端）。
- 群组分析：默认**关**（daemon 侧闸门，宿主只能通过 `privacy.set` 申请）。
- L1-out：默认**开**（通道可关，见 §8 的 D1 口径问题）。

### 6.5 WAL 与只读直连（重要，勿回退）

- 用户库与分析库：`journal_mode=WAL` + `synchronous=NORMAL`（SQLCipher 会加密 WAL 页）。
- `db.grant` 前：`wal_autocheckpoint=0` → `wal_checkpoint(TRUNCATE)` → 发授权。
- HV 侧：`file:...?immutable=1` 打开主库（只读 bind mount 下不能建 `-shm`）。
- 授权窗口内**不要**恢复自动 checkpoint，否则主库被改、HV 可能读到撕裂数据（v13 修的就是这个）。

### 6.6 L1-out 与 MQTT

- L1-out：5 min 节流、`request_id`、证书 pin、到期 ≤30 天自动续期、`.renewed` 内存生效。
- 续期端点：`POST <L1OUT_ENDPOINT>/v1/cert/renew`（边侧契约未正式下发，端侧按 `97` 文档实现）。
- MQTT：3.1.1、QoS1、TLS1.3+mTLS、`--mqtt-advice-topic`、`--mqtt-cert-pin`。

### 6.7 命名与部署路径

- 二进制/单元/组统一 `mt-hypervisor`；旧名 `hypervisord` 只保留兼容符号链接。
- 安装路径 `/usr/libexec/orange-pi-terminal/mt-hypervisor`；socket `/run/mt-hypervisor/hypervisor.sock`。

## 7. 踩坑清单（含根因，避免重复踩）

| 现象 | 根因 | 修法 |
|---|---|---|
| 部署后程序找不到 `libQt6Network.so.6` | rpath 未覆盖 `network_proxy`/`file-daemon`/主程序 | `deploy_pi.sh` 统一追加 `$QT_LIB` rpath |
| `file-daemon: cannot read token file` | `ProtectSystem=strict` 下 `/run` 只读 | `RuntimeDirectory=orange-pi-file` + `ExecStartPre` 自生成 token |
| systemd 反复重启撞 restart counter | 旧失败单元残留 | 部署脚本先 `reset-failed` 再 `restart` |
| `QSettings`/`DatabasePath` 拒绝用户 ID | 用户 ID 含 `-` 不合法 | 测试用 `storageuser`/`legacyuser` |
| 限流窗口每次重置 | `startMs=0` 当哨兵，`elapsed()==0` 时误判 | 哨兵改 `-1`；测试用 `ORPI_RATE_WINDOW_MS=60000` |
| HV 只读打开库后报 `unable to open database file` | WAL 需要建 `-shm`，只读挂载不允许 | `checkpoint(TRUNCATE)` + `immutable=1` |
| DB 写入 p95 10.2 ms 超标 | DELETE journal 模式 | WAL + `synchronous=NORMAL`（0.5 ms） |
| `QObject::connect` 编译错 | `HypervisorClient` 不是 QObject | 用 `&edgePairing_` 作 context |
| `setEdgeMqttConfig` 链接错 | 声明 7 参数、定义 6 参数 | 补齐 `adviceTopic`/`certificatePin` |
| `DeviceIdentity` 未限定名 | `MqttClient.cpp` 不在 `hypervisor` 命名空间 | `hypervisor::DeviceIdentity::` |
| 集成测试 hello 断言失败 | 改名后仍期望 `server=="hypervisord"` | 断言改 `mt-hypervisor` |
| `user_database_test` 用例没编译进去 | 测试文件锚点失配 | 重新插入用例（现 23/23） |
| 部署后整机断网（浏览器/微信/DSH） | `orpi-egress` 绑 `app.slice`，把整个用户会话 reject | 部署脚本在所有 x86 设备上跳过（`103`） |

## 8. 未完成 / 搁置 / 待决

| 项 | 状态 | 说明 |
|---|---|---|
| 三台真机 + 72 h（§11.1） | 搁置 | 需要真实硬件；脚本 `tools/perf/hypervisor_stability.sh` 已就绪 |
| 边侧联调（配对确认、证书续期真实端点、MQTT broker 订阅） | 待外部 | 端侧契约与实现已完成，等边侧接口 |
| 模型层 §4.3（ONNX 推理） | 搁置 | 端侧当前只有规则路径；模型文件与训练脚本在 `models/`、`tools/train_*.py` |
| D1：L1-out 默认出端口径 | 待产品裁决 | 方案 §0.2/§8.1 说默认开，§4.7 说建议通道默认关；实现取"总开关开、通道关" |
| V13-2：`-wal`/`-shm` 权限 | 观察项 | umask 可能 0644；WAL 内容已加密，`-shm` 仅索引，目录 0750 |
| 到达率/k 分布/补传统计 | 待真机 | 需真实流量验证 §11.4 |

## 9. 命令手册

### 9.1 每开一个新 shell

```bash
cd /home/yuanzingo/文档/deepseek-harness/default-workspace
source Multi-Function-ESP32-Pi-Terminal/pi_terminal/scripts/env.sh
```

### 9.2 构建

```bash
cmake -S Multi-Function-ESP32-Pi-Terminal/pi_terminal \
      -B .orpi-test-build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build .orpi-test-build -j"$(nproc)"
```

### 9.3 测试

```bash
ctest --test-dir .orpi-test-build -j"$(nproc)" --output-on-failure
# 单跑
.orpi-test-build/hypervisor_test
.orpi-test-build/user_database_test
.orpi-test-build/mqtt_client_test
```

### 9.4 部署（会自己 sudo 提权）

```bash
sudo Multi-Function-ESP32-Pi-Terminal/build_scripts/deploy_pi.sh \
     /home/yuanzingo/文档/deepseek-harness/default-workspace/.orpi-test-build
Multi-Function-ESP32-Pi-Terminal/build_scripts/verify_install.sh
```

> 开发机（所有 x86 设备）部署会**跳过** `orpi-egress`（出口白名单），否则它绑
> `app.slice` 会掐断整个用户会话（浏览器/微信/DSH）。需要时用
> `ORPI_ENABLE_EGRESS=1` 强制启用。详见 `103-dev-deploy-egress-2026-11-11.md`。

### 9.5 health

```bash
python3 - <<'EOF'
import socket, struct, json
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect("/run/mt-hypervisor/hypervisor.sock")
b = json.dumps({"schema":"orpi.hv.ipc.v1","id":"h1","method":"health","params":{}}).encode()
s.sendall(struct.pack("<I", len(b)) + b)
n = struct.unpack("<I", s.recv(4))[0]
buf = b""
while len(buf) < n:
    buf += s.recv(n - len(buf))
print(json.dumps(json.loads(buf)["result"], ensure_ascii=False, indent=1))
EOF
```

### 9.6 性能

```bash
Multi-Function-ESP32-Pi-Terminal/tools/perf/headless_memory.sh \
    .orpi-test-build/orange_pi_terminal_headless
Multi-Function-ESP32-Pi-Terminal/tools/perf/hypervisor_stability.sh 72 300
```

### 9.7 契约

```bash
python3 Multi-Function-ESP32-Pi-Terminal/tools/contracts/check_contracts.py --check
```

### 9.8 服务

```bash
systemctl status mt-hypervisor
journalctl -u mt-hypervisor -n 50 --no-pager
systemctl restart mt-hypervisor
```

### 9.9 读技术方案 docx

```bash
pandoc -t plain --wrap=none \
  "/home/yuanzingo/pr-work/orpi2/docs/architecture/端边云技术方案-v2.2.docx" \
  -o /tmp/plan-v2.2.txt
wc -l /tmp/plan-v2.2.txt   # 约 1,870 行（含空行）
```

用 `sed -n 'A,Bp'` 分段读；写清单时按章节引用（§x.y）而不是行号。

## 10. 工作约束与用户偏好

1. **只看端侧**：边/云/模型层/真机验收只在清单里标外部依赖，不展开实现。
2. **中文**：思考、回复、文档正文用简体中文；代码、路径、标识符保持英文。
3. **提交**：`type(scope): 中文描述`；**只提交本地，不 push**；每次提交后 worktree 干净。
4. **文档编号**：本目录递增到 `102`，下一个新文档用 `103`，同时在 `README.md` 顶部表格加一行。
5. **清单文件**：写到 workspace 根，命名 `Pi-Terminal-HyperVisor-差距与对照-vN-YYYY-MM-DD.md`，
   不进仓库。
6. **先清单后动手**：用户要先看清单再决定"修/全做"，不要未经确认大改。
7. **每轮交证据**：测试数量、部署结果、health 字段、性能数字，直接贴数字。
8. **sudo**：部署/安装需要密码，向用户索取（不要写进仓库文档）。
9. 用户会问元问题（进度、压缩次数、耗时），直接查证据回答，不要含糊。

## 11. 下一个会话的开场（可直接粘贴）

> 继续 Orange Pi 终端项目。仓库 `Multi-Function-ESP32-Pi-Terminal`，代码基线 `dc4b6b3`，
> 端侧 v5–v13 对齐已完成。先读
> `Multi-Function-ESP32-Pi-Terminal/docs/devdocs/102-session-handoff-2026-11-11.md`，
> 然后按我下面的要求做：<要清单 / 修某项 / 部署验证 / 其他>。

如果要继续对照，建议开场补一句：
「基准是 `/home/yuanzingo/pr-work/orpi2/docs/architecture/端边云技术方案-v2.2.docx`，
只看端侧，清单写到 workspace 根，命名 v14。」

## 12. 术语表（新会话没有历史上下文时先看这里）

| 术语 | 含义 |
|---|---|
| HyperVisor / `mt-hypervisor` | 端侧常驻 daemon，负责本地建议、匿名聚合、出端；二进制与 systemd 单元同名 |
| 宿主 | 终端 GUI 进程（`orange_pi_terminal`），通过 UDS 调 daemon |
| L1-out | 端侧向边/云上报的通道（34007 本地代理出口），带节流与证书固定 |
| agg / L3 | 聚合表 / 建议表；对应 `analytics.db` 的三类数据 |
| outbox | 出端待发队列（`outbox.jsonl`），QoS1 发送、已发 30 天/未发 7 天保留 |
| k 抑制 | 群组统计样本 < k（默认 5）时不出端，`health.agg_suppressed` 可观测 |
| 假名 | `subject=HMAC-SHA256(device-salt, userId)[0:8]`，16 hex，出端唯一身份 |
| `device-salt` / `device-key` | 状态目录里的设备密钥材料；`device-key` 由 salt 派生，用于 hello 签名 |
| 边（edge） | 边侧服务（配对、建议、证书续期、MQTT broker）；端侧只负责契约与调用 |
| 34007 | 本机 advice 通道端口，宿主不直连公网，统一走它 |
| headless | 无 QML 的无头模式（`orange_pi_terminal_headless`），只链 `terminal_core_base` |
| `db.grant` | 宿主把用户库只读授权给 daemon 的短时窗口（5 min），HV 用 `immutable=1` 读 |

## 13. 工作区里其他目录（别混淆）

| 路径 | 说明 |
|---|---|
| `Multi-Function-ESP32-Pi-Terminal/` | **唯一在用的仓库**，所有改动提交到这里 |
| `Pi-Terminal-battery/` | 旧副本，只读参考，不要改 |
| `pr-work/orpi2/` | 技术方案 docx、架构图、PR 材料，只读 |
| `.orpi-test-build/` | 测试构建目录（仓库外），不要删 |
| `Pi-Terminal-HyperVisor-差距与对照-v*.md` | 历史对照清单，只读档案 |
| `orpi-inspect/` | 早期检查工具，只读 |

> 其中「§4.3 模型层搁置、端侧只有规则路径」已被 `112`–`114` 三篇模型层文档取代（shared_student INT8 + C++ 推理 + per-metric head 接口 + LLM 兜底）；边/云与三台真机项仍成立（2026-12-06 复核）。
