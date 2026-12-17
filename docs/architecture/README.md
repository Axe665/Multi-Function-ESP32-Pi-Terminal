# 端-边-云架构资料

> 2026-12-04 审计后修订：见文末变更记录。文档导航见 [文档总索引](../README.md)。

本页是端-边-云的需求基线与端侧实现状态。2026-12 后续的通用 ESP 传输运行时、BLE/LAN 四种传输模式与 NFC UID 匿名化分别见
[通用模块传输运行时](../design/generic-module-runtime.md)、[模块 BLE / LAN 传输路线](../design/module-ble-transport.md) 和
[桥板 RC522 UID 匿名化](../design/nfc-uid-anonymization.md)；本页状态表未逐条复测这些改动。

## 基线文件

| 文件 | 内容 |
|---|---|
| [`端边云架构图-v2.3.png`](端边云架构图-v2.3.png) | 架构图（2560×1440） |
| [`端边云架构图-v2.3.html`](端边云架构图-v2.3.html) | 同一张图的可交互版本，浏览器打开 |
| [`端边云技术方案-v2.3.docx`](端边云技术方案-v2.3.docx) | 完整技术方案（内部基线，**需求侧**权威） |

**v2.3 是唯一的方案基线**（2026-11-11）。v2.2 及更早版本已删除。v2.3 相对 v2.2
只改模型选型与内存/延迟预算，不动三台终端、边、云的主架构：

| 项 | v2.2 | v2.3 |
|---|---|---|
| 端侧模型 | 规则 + ONNX；Qwen2.5-0.5B 离线兜底（默认关） | **判断和文案分开**：规则 + trend-mlp 负责判断，Gemma 3 270M 只把候选建议写成 ≤40 字中文（候选为空时可补一条低置信度建议）；0.5B 删除 |
| 端侧输出 | `text / risk / confidence / source` | 模型只出 `text / confidence`，`risk` 由规则给，宿主合并成现有 advice payload |
| 端侧训练 | 未定义 | CPT 1–2B token + SFT 2–5 万条 + 中文词表裁剪（附录 G） |
| 端侧常驻内存 | ≤120 MB | HyperVisor ≤120 MB；ONNX ≤60 MB + 文案模型 ≤200 MB |
| 端侧延迟预算 | ONNX p95 <200 ms | trend-mlp p95 <50 ms；端侧文案生成 p95 ≤15 s |
| 云端模型 | Qwen2.5-7B q4 | Qwen3.5-9B q4，关 thinking，4K 上下文 |
| 云端卡型 | P104-100 8GB | 待定（只定模型，不锁型号） |

## 历史资料

- [主机与模块连接（历史版）](connection.md) — 清理前的“系统如何连接 / 技术图解”与 8 张旧图，未按当前实现更新。
- [端-边-云架构草案（历史版）](架构草案.md) — 早期草案笔记：端侧改造、HyperVisor、边/云职责。
- [旧 HyperVisor 架构图](../assets/hypervisor-architecture-2026-11-10.png)（[SVG](../assets/hypervisor-architecture-2026-11-10.svg)）— 旧版架构示意，供追溯。
- [完整技术规格（Word）](../RaspberryPi_ESP32_Modular_Terminal_Technical_Spec.docx) — 旧版完整技术说明；与当前代码冲突时以代码为准。
- [技术咨询报告（Word）](../TECHNICAL-ADVISORY-REPORT.docx) — 历史技术建议报告。

> 读法：**需求**以 v2.3 docx 为准；**实现**以本文状态表 + `pi_terminal/` 代码为准。
> 状态表每条都带 `file:line`，核对于 2026-12-04。代码仍在变动，改动后请同 PR 更新本表。

---

## 一、端侧实现状态（2026-12-04 对代码核对）

状态定义：

- **已实现**：代码里有入口，能构建出产物，且有测试或真机记录；
- **部分实现**：主链路在，但某一档/某一后端缺失，靠降级跑；
- **未交付**：仓库里没有对应产物，或依赖的运行时不具备。

| 章节 | v2.3 要求 | 状态 | 代码证据 |
|---|---|---|---|
| §3.2–3.4 | manifest 带 `data_schema`，通用表 `module_records`，字段级校验 | **已实现** | `pi_terminal/src/core/ModuleManager.cpp:59`（`platform_api != 2` 拒载）、`:66`（缺 `data_schema` 拒载 `MANIFEST_SCHEMA_MISSING`）；`pi_terminal/src/core/DataSchema.cpp:99,121-128`；表 `UserDatabase.cpp:108`、索引 `:122-125`（`module_records`） |
| §3.6 | `module-devkit schema init/check/migrate` | **已实现** | `module-devkit/module_devkit.py:1424-1441`（三个子命令与分发）；实现体 `:1006`（init）、`:1025`（check）、`:1060`（migrate） |
| §4 | `mt-hypervisor` 常驻进程、假名聚合、k≥5、`agg`/`outbox`、`appAdvice` | **已实现（端侧）** | `pi_terminal/src/hypervisor/` 42 个文件（审计时 8957 行，复核时 9194 行，代码仍在增长）；`HypervisorAnalyticsStore.h:14`（`agg` / `advice` / `outbox` 三表）；`ServerSideAggregator.h:47`（k<5 不写 telemetry）；可执行 `pi_terminal/build-x86/mt-hypervisor`、`build-pi653/mt-hypervisor` |
| §4.3 / 附录 G | 规则 + trend-mlp 判断、Gemma 3 270M 写文案（llama.cpp）、云端 Qwen3.5-9B，校验不过回规则模板 | **部分实现**：规则 + 文案模型在；trend-mlp 只有后端没有模型；判断实际由 `SharedStudentModel` 承担；云端 9B 未拉取 | 规则 `src/hypervisor/RuleEngine.cpp`；文案 `AdviceTextWriter.h:21,124`、`scripts/advice_backend.py`；trend 后端 `scripts/trend_model_backend.py`，模型 `models/trend-mlp.onnx` **不存在**（`CMakeLists.txt:1593` 以 `OPTIONAL` 安装）；判断侧 `SharedStudentModel.h:14,35`；降级 `TrendModelClient.h:11-18` |
| §4.7 | 第 7 条出网通道 `34007`（advice） | **已实现** | `src/net/NetChannels.h:22`（`AdvicePort = 34007`）；策略 `src/net/NetworkPolicy.cpp:17,87`；gate `src/core/NetworkGate.cpp:101,114`；出端 `src/core/L1OutClient.cpp:93`；代理 `src/net/ProxyServer.cpp`；nft `packaging/net-egress.sh`；单元 `packaging/mt-hypervisor.service` |
| §5.7 | 设备证书 / CSR / 与边配对 / mTLS 上报 | **已实现（端侧）** | `src/core/EdgePairing.h:25,29`（EC P-256 设备密钥 + CSR + `/pair/redeem` + 证书落盘）；身份文件 `src/security/HostIdentity.h:26`；mTLS 发送 `src/hypervisor/HypervisorOutboxSender.cpp:387`。边侧续期策略见第四节（边/云核对） |
| §5.10 | headless 构建、10 用户轮换、`--user-rotate` | **已实现** | `pi_terminal/CMakeLists.txt:262`（`orange_pi_terminal_headless`）、`:266`（`TERMINAL_ALLOW_USER_ROTATE`）、`:1127`（`headless_rotation_test`）；`tests/headless_rotation_test.cpp:53` 用 `ldd` 断言不链 `Qt6Quick`；产物 `build-x86/orange_pi_terminal_headless` |
| §6.1 附 | 模块数据以「数据胶囊」形式回显（助手 → 模块 → 已连接模块） | **已实现** | 契约 `contracts/manifest/data-schema.v1.json`（record 的 `summary` / `stale_after`）；解析 `pi_terminal/src/core/DataSchema.cpp`；查询 `UserDatabase::latestModuleRecords()`（按 `module_id+instance+record` 取最新）；渲染模型 `src/core/ModuleSummaryModel.{h,cpp}`；UI `pi_terminal/qml/AdviceWidgetsPanel.qml`（`ModuleBadge`）；测试 `tests/module_summary_test.cpp`。模块只写 manifest，不写界面代码 |
| §8.2 / §8.3 | `device_salt`、L1-out 默认出端、per-subject 删除 token | **已实现** | `device_salt` 与 subject 派生 `src/hypervisor/HypervisorIdentity.h:10-11`；L1-out `src/core/L1OutClient.h:16`、`L1OutClient.cpp:91-93`；per-subject 删除 `HypervisorAnalyticsStore.cpp:322`（`deleteSubject`）、`:377`（`deleteSubjectOutbox`） |

### 端侧是两个模型（一大一小）

端侧跑的不是一个模型，而是两个，分工不同：

| 角色 | 模型 | 体积 | 谁用 | 何时跑 |
|---|---|---|---|---|
| **判断**（小） | `models/shared_student/shared_student_int8.orpi` + `head_generic.orpi` | **18.2 MB** | `SharedStudentModel`（纯 C++ INT8 MatMulInteger，无 onnxruntime） | 每次评估趋势/异常时 |
| **文案**（大） | `models/advice/advice-270m-pruned-q4_0.gguf`（默认 fast）<br>`advice-270m-q4_0.gguf`（full） | **80.9 MB** / **238 MB** | `AdviceTextWriter` → `llama-server` 子进程 | 规则选定建议后，把候选写成 ≤40 字中文 |

- 两者都是**端侧小模型**（相对云端 Qwen3.5-9B），随整包发布、不热更。
- 判断与文案分离是 v2.3 的设计（§0.1-8「判断和文案分开」）：`risk` 由规则/判断侧给，文案模型只出 `text + confidence`。
- `trend-mlp.onnx` 是 v2.3 设想的第三种「增强判断」路径，**未交付**；缺它时判断回落到规则 + shared student，功能不断链（见下节「真正的缺口」）。
- 代码默认走 **fast（80.9 MB）**（`AdviceTextWriter.h:124`），因为 Pi 3B 只有 1 GB 内存；full 需要在设置里显式切档。

### 之前写错、现已证伪的一条

旧版本这张表最后一句是「边、云两仓按 `orpi.telemetry.v1` 已经能收，但这份包目前没有端在发」。
**这句不成立**：端侧 `ServerSideAggregator` 已在组 `orpi.telemetry.v1` 载荷
（`src/hypervisor/ServerSideAggregator.cpp:258`），由 `HypervisorOutboxSender`
经 MQTT 发出（`HypervisorOutboxSender.cpp:279`；状态主题 retained 见 `:312,323`）。
是否真的出端取决于部署是否配了边/云 endpoint 与证书，但「没有端在发」是错的。

### 真正的缺口（不要粉饰）

1. **`trend-mlp.onnx` 未交付。**
   - 仓库里没有该文件（`find . -name trend-mlp.onnx` 无结果），`CMakeLists.txt:1596`
     用 `install(... OPTIONAL)` 装它，缺了也不报错；
   - Python 侧 `onnxruntime` 未安装（2026-12-04 执行 `python3 -c "import onnxruntime"` 失败）；
   - 后端在缺模型/缺运行时时返回 `onnxruntime_missing` 并降级（`TrendModelClient.h:11-18`、`:209`）；
   - 因此当前的「判断」由 `SharedStudentModel`（INT8 `.orpi` 产物）与规则承担，
     v2.3 §11.2 的「trend-mlp p95 < 50 ms」**没有实测对象**。

2. **文案模型实物与文档口径不一致。**
   - 实物：`advice-270m-pruned-q4_0.gguf` **84,844,992 字节（80.9 MiB，fast）**、
     `advice-270m-q4_0.gguf` **249,578,176 字节（238.0 MiB，full）**；
   - 代码默认 `fast`（`AdviceTextWriter.h:124`；宿主侧 `HypervisorClient.cpp:56-59`
     以 `advice/modelVariant` 的默认值 `fast` 恢复）；
   - v2.3 附录 G 写的是「Gemma 3 270M ≈150 MB、裁剪后 60–90 MB」。`full` 超预算约 90 MB，
     这也是默认改成 `fast` 的原因；`full` 仍可通过设置页/IPC 切回。

3. **真机延迟超预算。**
   - 2026-11-13 的 Pi 3B 部署记录：UI 全速渲染时单次文案推理 **25–45 s**，停 UI 后 17 s
     （早期 Pi 3B 部署记录，已移除）；
   - 这不是 p95 采样，只是单次记录；但已明显超过 v2.3 §11.2 的 p95 ≤15 s；
   - 2026-12-04 审计时点**未复测**，不写「已修复」。

4. **P2 项：迁移数据归属、旧表只读等。**
   - 这两项正在由另一个施工员修改，审计时点没有可验证的结果；
   - 现象、验证命令与归属统一记在 [`../known-issues.md`](../known-issues.md)，
     本文不承诺「已修」。

---

## 二、与 v2.3 的有意偏差

这些不是遗漏，是实现时对需求的有意调整。每一条都能在代码里找到出处：

| 项 | v2.3 写法 | 实际实现 | 理由与出处 |
|---|---|---|---|
| HyperVisor 网络隔离 | 独立 netns（`PrivateNetwork=yes`） | `IPAddressDeny=any` + `IPAddressAllow` 白名单（localhost / 私网 / 链路本地） | `PrivateNetwork=yes` 会连 `127.0.0.1` 一起隔离，HV 就连不上宿主代理了；`packaging/mt-hypervisor.service:29-41`。模块 worker 仍用 `PrivateNetwork=yes`（`packaging/orange-pi-worker@.service:17`） |
| 「短时只读密钥」 | 宿主下发短时只读密钥 | 传的是用户库**主密钥**，靠 60–600 s TTL + `mode=ro` + `immutable=1` 约束 | `HypervisorClient.cpp:653`（`session_->databaseKey()`）、`:661`（`ttl_ms = 300000`）；daemon 只校验 32 字节并只读打开 `HypervisorEngine.cpp:1607,1623`。密钥本身仍是主密钥，泄了就能解密整库 |
| TLS 版本 | 未逐处写明 | 统一 `QSsl::TlsV1_2OrLater` | Pi 上 TLS 1.3 与旧 broker 有过 `decrypt error`（`MqttClient.cpp:224-225`、`HypervisorOutboxSender.cpp:386-387`、`L1OutClient.cpp:184-185`、`HotspotLanTransport.cpp:15`） |
| advice 通道默认状态 | §4.7「默认关闭」 | **默认放行**，其余六通道默认拒绝 | 产品决策：边存在即自动上报云推理；`NetworkGate.h:181`（`adviceAllowed_ = true`）、`NetworkPolicy.cpp:85-88`（`initialPolicy()`）。用户仍可在联网权限页单独关闭（走 root 策略文件，见 [`../networking.md`](../networking.md)） |
| 证书存放位置 | `/etc` 下的设备证书 | 存 `AppConfigLocation`（用户配置目录），随用户/备份走 | `HostIdentity.h:26`、`TrustStore.cpp:24`、`uid_index_key.cpp:18`；不再要求 root 写 `/etc` |
| `cloud.json` | §5.9 静态地址兜底（完整云配置） | **只实现 `endpoint` / `cloud_endpoint` 两个键**，其余忽略 | `TerminalApplication.cpp:1032-1040`；端不直连云，证书/CA 仍来自部署环境变量 |

---

## 三、超出 v2.3 的功能（实现里多做的）

这些功能不在 v2.3 的需求条目里，是代码已经做了、文档没写的。列出来是为了避免
「文档没写 = 没有」的误判；是否保留由产品决定。

| 功能 | 做了什么 | 出处 |
|---|---|---|
| 附件声明 | `data_schema.attachments` 布尔字段，宿主据此放开模块附件目录 | `src/core/DataSchema.cpp:121-128`、`src/app/TerminalApplication.cpp:1218-1219` |
| `module_records` 第三索引 | `scope` / `time` 之外再加 `module_records_instance(module_id, instance, record, recorded_at DESC)` | `src/security/UserDatabase.cpp:122-125` |
| 时间窗校验 | `advice` 请求的 `window_ms` 只接受 `0..604800000`，超出返回 `INVALID_ARGUMENT` | `src/hypervisor/HypervisorEngine.cpp:1151` |
| series / 补读自保护 | 补读查询硬上限 5000 行；建议历史 `limit` 裁剪到 200 条 | `HypervisorReadStore.h:32-34`、`HypervisorEngine.cpp:1109` |
| 建议历史（v2.3） | 建议文本存**用户库** `advice` 表（随用户加密），设备库 `advice` 停写；`advice_staging` 只存夜间未登录暂存，登录后由宿主迁入用户库 | `src/security/UserDatabase.cpp`（`appendAdvice`）、`src/hypervisor/HypervisorAnalyticsStore.cpp`（`insertStagingAdvice`）、`src/core/HypervisorClient.cpp`（`persistAdviceRows`） |
| 夜间多用户（v2.3） | 夜间推理覆盖 1/3/5 个最近登录用户（假名持久化在 `state-dir/night_users.json`），默认 1 | `src/hypervisor/HypervisorEngine.cpp`（`tickNightAdvice`） |
| 磁盘水位 | 可用空间低于阈值（默认 100 MiB，`ORPI_STORAGE_MIN_BYTES` 可覆盖）拒绝普通写入，并在设置页可见 | `src/security/UserDatabase.h:182-185`、`src/ui/SystemTools.h:86` |
| L2 聚合节流 | 5 min 节流窗，`force` 仅供测试/手动刷新 | `src/hypervisor/ServerSideAggregator.h:48` |
| 夜间自动推理 | 夜间窗口（起止分钟，`start == end` 视为关闭）内自动跑建议 | `src/hypervisor/HypervisorEngine.cpp:1004-1024` |
| MQTT status / cmd / ack | 除 telemetry 外实现 retained status、下行 `report_now`/`set_cadence`/`ping` 与 ack | `src/hypervisor/MqttClient.h:29-30,54-55`；发送 `HypervisorOutboxSender.cpp:218,229` |

---

## 四、边 / 云实现核对（2026-11 记录，2026-12-04 未复测）

边、云两仓按 v2.3 §5 / §6 逐条核对过；功能项与两仓 README 的「逐条对照」表一致。
下表只列**还没完全做到**的部分，避免把「默认没开」写成「已支持」。本节是 2026-11 的记录，
2026-12-04 这次只核端侧，没重跑边/云。

| 层 | 章节 | 要求 | 现状 |
|---|---|---|---|
| 边 | §5.7.3 | 证书到期前 30 天自动续期 | 只在到期前 30 天写审计提醒；续期由终端提交 CSR 调 `/renew`，边不代签（端仓本轮不动） |
| 边 | §5.1 / §13.2 | 宿主跑 Avahi + chrony | 已加 `scripts/verify_host.sh`，本机 avahi-daemon + chrony 均 active；目标机还没跑 |
| 云 | §8.2 | Postgres 卷加密 | `scripts/setup_encrypted_volume.sh` 支持 loop / 块设备，但本机只做了 `--dry-run`，没真格式化盘 |
| 云 | §11.3 | 9B q4 p95 ≤30 s、72 h | 模型未拉取、无推理卡；`scripts/bench/` 已备好采样脚本，未执行 |
| 云 | §6.8 / §11.3 | NVIDIA / AMD 真卡 | `/health` 与 compose 覆盖文件已支持 CUDA / ROCm，未在真卡上跑过 |

2026-11 已补掉的代码项（记录，供回溯）：

- **MAD**：过去 24 h 的 median/MAD 算稳健 z，阈值 3.5、连续 2 窗口；样本 <5 或 MAD=0 回退基线 z。
- **min/max 拦截**：边与云的摄取白名单补了 `min`/`max`，出端载荷带这两个字段直接 422 并计 `raw_rejected`（§8.2）。
- **吊销断连**：宿主 systemd user timer 每 5 s 比对 `crl.pem`，变了就 SIGHUP broker，不用挂 docker socket。
- **边库默认加密**：新装自动生成 `data/edge.key`；加密库快照改用 `VACUUM INTO`；明文老库有迁移脚本。
  这台 demo 边库已用脚本迁成 SQLCipher（`/health` 的 `db_cipher=sqlcipher`、`db_key=file`、`db_plaintext_existing=false`），
  迁移后同一把 key 会被重启复用。
- **报告状态与 token**：`ai_reports.status` 记 `ok`（模型生成）/ `fallback`（规则兜底），列表与详情都显示，token 一并展示。
- **模型 SHA256 清单**：首次看到模型 digest 就写进 `data/model_manifest.json`，`/health` 用它比对；
  `CLOUD_OLLAMA_SHA256` 仍可覆盖。
- **TOTP**：只配 `CLOUD_ADMIN_PASSWORD` 不配 `CLOUD_ADMIN_TOTP` 现在会拒绝登录。
- **宿主依赖自检**：边仓 `scripts/verify_host.sh` 检查 Avahi 与 chrony。
- **文档口径**：P104 具体型号已从 §0.1 / §6.6 / §6.8 / §10 / §13.3 / 附录 D 改成「GPU 卡待定」，只保留在
  v2.2→v2.3 对比表的旧值列；§6.3 模式 A 改为「OpenAI 兼容 API，默认 qwen3.5，可配」；
  §6.1 数据卷去掉没有实现的 `uploads`；§6.2 的 `ai_reports` 补 `scope_id`、`status`；§5.2 的 `ack` 方向改为「边→端」；
  §5.4 趋势的采样与基线口径按实现写清楚（5 min 入库、24 h 按 15 min、更长按 1 h；z 用同小时基线）。

2026-11 用容器冒烟验证过的链路：

- 群体分析开关：边 `PUT /settings` 关掉后，总览、设备详情、series、heatmap、anomalies、advice、batches、wordcloud 全部 `insufficient`；
  报表只带设备在线状态；云 `edges.group_analysis=false`，总览标出该边、日聚合与对比不再包含它；重新打开后恢复。
- mDNS：云广播的 `ca_fp` 与边预置 `cloud-ca` 的 DER 指纹一致（`d7f1ea4c0b11d9de`），边 `/discovery` 的 `source` 为 `mdns`，
  报表经 mDNS 地址走 mTLS 上报成功；指纹对不上时写 `mdns.cloud_rejected` 审计。
- 公网边界：8443 只通 `/ingest/edge-report` 与 `/health`，其余 403，无客户端证书连不上。
- 备份：`pg_dump` 保留 14 天、周日 gpg 加密副本、每月恢复演练。
- 吊销重载：`scripts/install_crl_reload.sh` 装 systemd timer，CRL 变化后 5 s 内 broker 日志出现 `Reloading config`。
- 加密边库：迁移后设备、总览、异常接口都正常；预览快照用普通 sqlite3 打不开。

---

## 变更记录

- **2026-12-04**：整篇按代码重写。删掉「端侧还没实现」表（8 行全部已被代码证伪），
  换成带 `file:line` 的「端侧实现状态」；新增「与 v2.3 的有意偏差」「超出 v2.3 的功能」两节；
  把真实缺口（trend-mlp 未交付、文案模型体积、真机延迟、P2 迁移项）单列，
  并明确 `ServerSideAggregator` 已在组 `orpi.telemetry.v1` 出端。边/云核对一节保留并标注为
  2026-11 记录、本次未复测。v2.3 docx 与架构图未改（需求基线）。
- 2026-11：v2.3 口径修正（P104 型号、ai_reports、ack 方向等），不新建版本。
