# devdocs 索引（历史开发日志）

本目录是**按日期排列的历史开发日志**：任务清单、评审意见、当轮验证结论。
共 **124 篇**编号文件（编号 12–135；01–11 的 P0 任务拆解已删除）。

> **这里写的都是「当时的状态」，不代表当前实现。**
> 当前状态以 [`../architecture/README.md`](../architecture/README.md) 与代码为准。
> 后续提交推翻旧结论时，不改历史日志，只在文末补 `> 已被 <commit/文档> 取代`。

阅读顺序建议：

1. 先看 [`../README.md`](../README.md) 的分类索引；
2. 需要某轮背景时，按文件名日期定位；
3. 发现记录与代码冲突：改专题文档，并在对应 devdocs 末尾补一行
   `> 已被 <commit/文档> 取代`。

## 与当前实现已不符的高危条目

下面这些条目里「已修 / 未修 / 未测」的结论**最容易被误读**，引用前先回代码核对：

| 条目 | 当时怎么写 | 2026-12-04 的事实 |
|---|---|---|
| `116-endside-gaps-2026-11-11.md` | 「50 项要求里 6 项未做、5 项部分实现；端到边与真机项搁置」 | 之后 118–135 又改了十余轮，这份「未做」清单已不能当现状；端侧状态看 `architecture/README.md` |
| `123-endside-gaps-fixed-2026-11-12.md` | 声称 A 组 + P2「全量」修完，证书吊销/schema 二验/删除权都已落地 | 后续 126/129 又列出残余问题；「已修」只代表当时改过，不等于验收通过 |
| `125-terminal-v23-gaps-fixed-2026-11-13.md` | 「已修 8 项」，并明说「模型层（trend-mlp ONNX、Gemma 270M 文案）不在本次范围」 | 文案模型后来已集成（127/128/131）；`trend-mlp.onnx` 至今未交付，`onnxruntime` 未安装 |
| `128-terminal-model-runtime-and-privacy-2026-11-13.md` | 文案生成「仍主线程同步等子进程，最长 15 s/指标」 | 后续已异步化（`AdviceAsyncWorker`）；以代码为准 |
| `129-endside-ten-gaps-2026-11-13.md` | E-09 文案 p95 ≤15 s「Pi 实机未测」 | 131 记录真机 25–45 s（UI 全速）、17 s（停 UI），已超预算；审计时点仍未做 p95 采样 |
| `131-pi-deploy-2026-11-13.md` | 单次推理 25–45 s、超时 25 s→60 s | 这是目前唯一的真机延迟证据，但属单次记录，不是 p95 |
| `124-battery-cross-deploy-2026-11-12.md` | 桥板电量补丁、Qt 6.5.3 交叉编译 | 构建目录/工具链口径以 `AGENTS.md` 与 `handover.md` 为准 |

最近几轮：

| 文件 | 主题 |
|---|---|
| `124-battery-cross-deploy-2026-11-12.md` | 桥板电量：补丁合并、Qt 6.5.3 交叉编译（工具链四个坑）、树莓派替换部署、gdb 断点实测 |
| `123-endside-gaps-fixed-2026-11-12.md` | 端侧补齐：证书吊销清单、schema 二验覆盖补读、删除权 `_subjects`、旧 API 校验、建议 record/窗口、趋势/稳健 z/连续 N 窗口、manifest 字段校验、CI 门禁；含 B 组「按文档改会坏功能」的例外说明 |
| `122-planter-fake-2026-11-12.md` | 盆栽演示模块落地：模块页高度改按 `implicitHeight`（去掉容器回写造成的绑定环）、manifest 指向 `ModulePage.qml`、假数据改由页面 QML 驱动（worker 无事件循环） |
| `121-mqtt-topics-2026-11-12.md` | 端内补齐：status（retained）/ cmd / ack 三条 MQTT 主题、`_orpi-device._tcp` 广播、两份契约；含假 broker 端到端测试 |
| `120-test-mode-sync-2026-11-12.md` | 测试模式：脚本按目录自动同步（ctest 98 + python 12 + node 3）、烘焙构建目录、`--list-tests` |
| `119-ui-lands-2026-11-11.md` | UI 落实补齐：建议未读清零、建议历史（daemon+UI）、health 面板、隐私恢复默认、FetchBudget 接线、模块 userContext、WiFi 配网搬进设置、设备状态归位 |
| `118-endside-verify-hardening-2026-11-11.md` | 补强三项：HV 内存改量真实 daemon RSS（37 MB）、双网切换 10 场景自动化、trend-mlp 训练规格 |
| `117-trend-mlp-training-2026-11-11.md` | **训练规格**：trend-mlp.onnx 的输入/输出/标签/数据/预算/导出/端上验收（等产物） |
| `116-endside-gaps-2026-11-11.md` | 端内补齐：health 数据质量统计、DB/HV/headless 性能预算断言、RTC 回退、v3 迁移文档；端到边与真机项标注搁置 |
| `115-data-schema-v3-migration-2026-11-11.md` | **操作指南**：数据格式 v3 迁移（manifest 写法、SDK 三命令、错误码对照、身份字段断言） |
| `114-model-head-llm-manifest-2026-11-11.md` | 模型层第三阶段：per-metric head 接口、LLM 兜底、模型 SHA256 清单 |
| `113-model-hv-integration-2026-11-11.md` | 模型层第二阶段：21 维 dimensionless_v1 + HV record/advise 合并模型建议 |
| `112-model-shared-student-2026-11-11.md` | 模型层第一阶段：shared student INT8 导出 + C++ 推理 + 与 ONNX Runtime 对齐单测 |
| `111-ui-pastel-o1-2026-11-11.md` | 端侧 UI：Pastel O1 助手卡片，落地 WiFi 配网/磁盘水位/mDNS 提示/假边计数/锁定倒计时/建议来源/证书 pin；brand 资源 |
| `110-v19-p0-legacy-schema.md` | v19 P0：legacy append* 去元数据 + HV 内置 legacy schema，示例模块数据可通过二验 |
| `109-v19-residual-fixes-2026-11-11.md` | v19 剩余：peer 组成员校验、MQTT keepalive 触发 failover、迁移审计、WAL 窗口后恢复、devkit --to/init、审计时序、删除后清缓存、规则异常检测 |
| `108-v19-p2-fixes-2026-11-11.md` | v19 P2：valid 过滤、schema 刷新、ABI 错误码、二验 fail-closed、host_arch、契约上限、k/window、配对超时、读白名单、HV 建议脱敏、契约 attachments |
| `107-v18-p1-fixes-2026-11-11.md` | v18 P1：hello 续期、无头 L2、prune 解耦、终端/ HV 读部署文件、批量转发、prune 作用域、手工录入去重、断连缓存 |
| `106-v18-fixes-2026-11-11.md` | v18 修复：HV 出站放行局域网、record 实时转发、旧表改通用表、`--modules-dir`、JSONL 默认关、hello 重握手、时钟自愈、无头数据面、GUI env、配对超时 |
| `105-v16-fixes-2026-11-11.md` | v16 修复：moduleDataApiFactory 装配断链、advice 代理只放行局域网、无头 RUNPATH、删除清内存、endpoint 环境变量、迁移行可见、演示不落盘、云端建议脱敏 |
| `104-v15-fixes-2026-11-11.md` | v15 修复：subject 16 hex 裁决、5 min 批次 per-subject、outbox 双写/JSONL 丢批/旧表增量迁移、MQTT 主题与 TXT `ca_fp`、静态地址、删除权撤回 outbox |
| `103-dev-deploy-egress-2026-11-11.md` | 开发机部署不再启用 orpi-egress：绑 app.slice 会掐断整个用户会话（含 DSH/微信） |
| `102-session-handoff-2026-11-11.md` | **会话交接**：v5–v13 端侧对齐现状、代码地图、契约、踩坑、命令手册、未完成项 |
| `101-autocheckpoint-2026-11-11.md` | v13：授权窗口内关闭 wal_autocheckpoint，保护 HV immutable 读 |
| `100-wal-readonly-2026-11-11.md` | v12：WAL 用户库与 HV 只读 bind mount 兼容（checkpoint + immutable=1 + busy_timeout） |
| `99-v11-fixes-2026-11-11.md` | v11 修复：MQTT keepalive、证书固定、WAL 存储评估（p95 10.2ms→0.5ms，WAL 加密回归） |
| `98-v10-fixes-2026-11-11.md` | v10 修复：续期生效/自动调度、返回 device/edge 校验、DB 写入 p95 与 headless 内存实测（DB 预算未达标） |
| `97-v9-cert-mqtt-2026-11-11.md` | v9 尾项：证书续期网络实现（端侧契约/落盘/错误码）与 MQTT 建议订阅（SUBSCRIBE/SUBACK/PUBLISH/PUBACK） |
| `96-v9-fixes-2026-11-11.md` | v9 收尾：hello.server/capabilities、按模块限流、证书续期与 MQTT 订阅占位 |
| `95-v8-notes-2026-11-11.md` | v8 收尾：§2.3 会话绑定口径、NTP 边界、证书吊销握手失败可观测（含方案修订建议） |
| `94-v8-fixes-2026-11-11.md` | v8 端侧修复：record 的 kind/schema_version、advice.req request_id、磁盘水位保护与 health.storage |
| `93-v7-fixes-2026-11-11.md` | v7 端侧修复：record 拒绝可见、配对 UI/端点闭环、旧表 30 天清理、词典脱敏、terminal_schema 独立库 |
| `92-v6-fixes-2026-11-11.md` | v6 端侧修复：schema 复核、kv 白名单、配对码、证书到期告警、headless 拆 QtQuick、k 抑制计数、L2 保留 30 天 |
| `91-v5-fixes-2026-11-10.md` | v5 修复：subject/subjects 16 hex、appAdvice payload、锁屏失效、L3 365 天、outbox 过期、ABI 错误码、边建议解析、mt-hypervisor 二进制与路径迁移、WiFi 切换 |
| `90-full-alignment-v5-2026-11-10.md` | 全量对照 v5：逐段重读 v2.2，发现 subject 16 hex（P0-4）、出端 16 hex（P0-5）、appAdvice 形态/锁屏/L3 保留等 |
| `89-p2-hardening-2026-11-10.md` | P2 批次：`origin=rule`、全局演示横幅、边发现提示端点、`mt-hypervisor` 单元迁移、subject 口径 |
| `88-privacy-plumbing-2026-11-10.md` | P0 收口：`privacy.set` 群体开关下发、L1-out `request_id`、个性化阻断出端 |
| `87-deploy-checklist-2026-11-10.md` | 部署批次清单：三台真机、无头 10 用户、72h、边侧配对 |
| `86-stability-smoke-2026-11-10.md` | 稳定性冒烟：10 min RSS 采样（-2%）、脚本 ORPI_STABILITY_SECONDS |
| `85-headless-acceptance-2026-11-10.md` | §11.1 无头模式：不加载 QML、10 用户轮换、库隔离实测 |
| `84-acceptance-report-2026-11-10.md` | 端侧验收报告：§4.4–§11 逐条证据与未完成项 |
| `83-mqtt-real-broker-2026-11-10.md` | 真实 mosquitto TLS/mTLS 联调：MqttClient CONNACK/PUBACK |
| `82-deploy-parity-2026-11-10.md` | 部署脚本补全：deploy_pi.sh 接入 hypervisord 系统级安装 |
| `81-mqtt-client-2026-11-10.md` | §4.6/4.7 最小 MQTT 3.1.1 客户端与 outbox QoS1 接入 |
| `80-system-signed-hello-2026-11-10.md` | 系统级 `--require-hello-sig` 开启与签名 hello 实测 |
| `79-system-service-enable-2026-11-10.md` | 系统级 hypervisord 启用：socket 权限、device-key 组读、rpath 修复 |
| `78-edge-discovery-2026-11-10.md` | §4.7 mDNS 边发现：avahi-browse、CA 指纹信任根、假边拒绝 |
| `77-attachments-demo-seed-2026-11-10.md` | §4.4 attachments/导出确认、§8.5 演示数据注入脚本 |
| `76-acceptance-2026-11-10.md` | §11 验收：性能 p95、稳定性脚本、数据质量检查 |
| `75-failure-modes-2026-11-10.md` | §4.8：聚合库损坏重建、磁盘满内存队列、补传、提示注入 |
| `74-privacy-demo-2026-11-10.md` | §8.1/8.2 删除权与脱敏、§8.5 演示模式与同意记录 |
| `73-telemetry-advice-portability-2026-11-10.md` | §4.6 telemetry advice[]/quality=low/outbox、§8.3 L0 导出 |
| `72-l1out-egress-2026-11-10.md` | §4.5 L1-out 出端：features.req、34007、mTLS、回退本地 |
| `71-db-file-privacy-2026-11-10.md` | §4.4/§4.5/§4.7：用户库迁 /var/lib、导出报告、隐私开关、34007 通道 |
| `70-alignment-residuals-2026-11-10.md` | §4.1/§4.2 残余：payload 复核、单调时钟、共享 device-key、mt- 路径 |
| `69-analytics-store-2026-11-10.md` | §4.2 设备聚合库：analytics.db 三表、k 抑制、保留期、outbox |
| `68-db-readonly-2026-11-10.md` | §4.2 对齐（A1）：DB 只读直连、短时密钥、7 天补读、审计 |
| `67-ipc-parity-2026-11-10.md` | §4.1 对齐：hello 会话签名、IPC 分片、record 字段、advice.req/report.now/ack |
| `66-alignment-round2-2026-11-10.md` | 矩阵第二轮：系统级部署实测、单元网络隔离修正、7 天基线回填、subjects 8 hex |
| `65-hypervisor-alignment-2026-11-10.md` | HyperVisor 对齐 v2.2：假名/device_salt、7 天基线、std、advice.req/report.now、1h 去重、退避 |
| `64-hypervisor-architecture-2026-11-10.md` | HyperVisor 当前实现架构图（宿主/IPC/引擎/规则/聚合/部署/未接线） |
| `63-p0-hardening-2026-11-10.md` | P0 硬化：TTL 收紧、UI 审计修复、契约 draft.2、模型口径裁决、产物存放；主机 81/81，Pi 未实测 |
| `61-shared-student-offline-2026-11-10.md` | **当前方案**：算法层 + 单一 25–40MB shared student（当前 33.95MB，50MB 上限）、离线手动推理；旧 15KB 方案作废 |
| `60-algorithm-model-layers-2026-11-10.md` | 算法层/模型层拆分：确定性特征/规则 vs shared encoder + per-metric head |
| `59-trained-models-2026-11-09.md` | 10 metric 模型、CPU 训练、780M/ROCm 未完成对比、模型包 |
| `58-generic-hypervisor-2026-11-09.md` | 泛化设计：metric profile、通用冷启动模型、Pi 预算、默认规则去模块绑定 |
| `57-multimetric-training-2026-11-09.md` | 多指标训练：健康/环境/盆栽/围界/通用 metric，样本/目录/标签/限制 |
| `56-hypervisor-round-wrapup-2026-11-09.md` | HyperVisor 集成收尾：宿主/QML/systemd/outbox、验证与未做清单；**Pi 未实测** |
| `55-hypervisor-skeleton-2026-11-09.md` | HyperVisor skeleton：UDS IPC、record/特征、规则建议、IAdviceModel 与 ONNX 训练说明；**Pi 未实测** |
| `53-p1-module-records-2026-11-09.md` | P1：module_records、备份 v3/后台任务、API v3、SDK schema；**Pi 未实测** |
| `54-p2-sdk-schema-2026-11-09.md` | P2：schema init/check/migrate C++ 扩展、SDK 快照同步、smart-planter 补 v3；**Pi 未实测** |
| `51-pbr-ttl-and-egress-2026-11-07.md` | PBR TTL 负偏差、egress cgroup 绑定、登录 KDF 异步化 |
| `50-*.md` | 发布收尾 |
| `45`–`49` | 恢复码、锁定建号、键盘避让、计算器历史、闹钟 |
| `37` | 部署与全量测试 |
| `20` | 构建/测试环境 |

04–11（P0 任务拆解与早期评审）已删除，代码与结论以 `pi_terminal/`、`docs/` 专题文档和 `tests/` 为准。

历史文件不删除：它们是“为什么这么改”的证据链；只在开头标注状态。
