# 端侧补齐：A 组与 P2 全量、B 组按文档对齐（2026-11-12）

承接 `Pi-Terminal-端侧实现与方案v2.3差距-2026-11-12.md` 的清单。本轮范围：
**A 组（端内可做）+ P2 全做；B 组以文档为主、只改端；模型产物与 ONNX 不做**。

## 1. 安全与协议

| 项 | 改动 |
|---|---|
| A1 证书吊销 | 新增 `hypervisor/TlsRevocation.{h,cpp}`：CRL 由部署侧转成「吊销序列号清单」（每行一个 hex，# 注释），路径 `/etc/orange-pi-terminal/tls/revoked-serials`，`ORPI_TLS_REVOCATION_LIST` 可覆盖。`MqttClient` 握手后、`L1OutClient` 响应后都比对序列号，命中即 `certificate_revoked`。为什么不用 `setRevocationCheckEnabled`：Qt 没有把 CRL 加进 X509 store 的公开 API，自签 CA 下不生效。新增单测 `tls_revocation`（4 例） |
| A2 schema 二验 | 抽出 `HypervisorEngine::schemaRejection()`，实时 record 与**只读直连补读**共用；补读还拦原始身份字段并计入 quality。审计按模块记 `db.read.module` |
| A17 ack 载荷 | `withAck` 回 `{code, message}` |
| A22 提示注入 | `AdviceTextWriter::inputToJson` 对候选文案与 label 做 `sanitizeForPrompt`（去换行/反引号/尖括号，截 500 字） |

## 2. 过滤层与聚合

| 项 | 改动 |
|---|---|
| A7 删除权 | 出端 payload 增内部字段 `_subjects`（假名前 16 hex），`OutboxSender` 发送前剔除；`deleteSubjectOutbox` 与内存队列都改读它（原来扫不存在的 `subjects` 字段，永不命中） |
| A19 k 占比空态 | `kGte5Ratio()` 空态返回 0；health 增 `k.decisions` 区分「没数据」与「不达标」 |
| A20 `bucket_ms` 语义 | 写 agg 时用 5 min 窗口起点（`windowStartMs`），与行内 n/mean/slope/z 一致；出端仍按 1 h 桶 |
| A18 审计 | `audit.jsonl` 每次写入后 `chmod 0600`；`db.grant` 之后按模块补记审计 |

## 3. 模型层（只做端侧逻辑，不交付模型）

| 项 | 改动 |
|---|---|
| A4 趋势判断 | `Rule` 增 `field`（last/slope/z/robust_z/mean/std）；默认规则与 `config/hypervisor-rules.default.json` 各加 `bp-systolic-rising` / `bp-systolic-falling` 两条斜率规则（阈值 ±15/小时） |
| A5 稳健 z | `WindowFeature.robustZ`；`BaselineStats.mad`（中位数绝对偏差 × 1.4826）；异常检测优先用 robustZ，MAD 为 0 时回退 z |
| A6 连续 N 窗口 | `Rule.consecutive` + `streaks_` 状态机（按 windowMark 去重，本轮未命中清零） |
| A21 领域建议 | 去掉 `confidence ≥ 0.6` 的高门槛（与「低置信度」方向相反）；输出置信度压到 ≤0.35 |
| A23 死代码 | 删除从未接线的 `LlmFallback`（文案后端只有 `AdviceTextWriter`） |

## 4. 数据接口与契约

| 项 | 改动 |
|---|---|
| A8 旧 API 校验 | `appendRaw` 增内置 legacy 字段白名单与 8 KiB 上限（原来 `appendSample` 等直接绕过 `validateRecord`） |
| A10 appAdvice | `refresh()` 增 record 参数并带进 `advice.req`；窗口放开到 0–7 天，非 5m/1h/24h 按「参考窗口」处理（`RuleEngine::matching` 不再据此收窄） |
| A11 items 字段 | `source=api` 的 items 补 `generated_at`；去掉逐条 `module_id`；`ruleId` 保留（QML 的「忽略建议/来源标签」要用） |
| A12 示例模块 | `modules/test_devices/CMakeLists.txt` 生成 `platform_api=2 / min_host_api=3 / data_schema`（129/130/131 原来会被 v3 宿主拒载） |
| B10 manifest 字段 | `verifyManifest` 校验 `control_protocol/data_protocol/max_payload/capabilities`；`module-devkit/template` 补齐三字段并同步 SDK 副本 |
| B3 命名 | `using HypervisorBridge = HypervisorClient;` |

## 5. 运维与安全基线

| 项 | 改动 |
|---|---|
| A13 内存 | `mt-hypervisor.service` `MemoryMax=128M → 320M`（daemon 120 + 模型 200） |
| A16 轮换参数 | 无头程序增 `--user-rotate`，仅 `BUILD_TESTING` 构建可用（`TERMINAL_ALLOW_USER_ROTATE`），生产直接返回 2 |
| A15 cloud.json | L1-out endpoint 未配置时读 `/etc/orange-pi-terminal/cloud.json` 的 `endpoint`/`cloud_endpoint` |
| A24 演示审计 | 无头演示开启群体分析时写一条 `privacy.set` 审计（target 带构建号） |
| B6 保留期 | 用户默认保留期 90 → 365，UI 增「365 天」档，`setRetentionDays` 接受 365 |
| B13 文案 | `NetworkPermissions.qml` 与 `docs/networking.md` 的「六项」改「七项」（含 advice/34007） |
| A25 CI | 新增 `.github/workflows/build-test.yml`：契约+schema 静态校验、Qt 构建、ctest（排除 UI 审计与真机用例） |

## 6. B 组中按文档改会坏功能的项（未改，需文档回改）

| 项 | 为什么不动 |
|---|---|
| B1 `PrivateNetwork=yes` | 会给 HV 独立 netns，127.0.0.1 也被隔离，34007 本地代理与局域网边都连不上；现用 `IPAddressDeny/IPAddressAllow` 表达同一意图 |
| B2 `RuntimeDirectory` 放 service | systemd 每次重启会重建目录并删掉 socket，宿主 ENOENT；已移到 socket 单元 |
| B4 消费方「mt-hypervisor」 | 实际是宿主 `L1OutClient`（需要隐私开关与用户库权限），搬进 daemon 是大重构 |
| B5 保留期「7 天 / 30 天」 | 两句都对：已发送 30 天、未发送 7 天（`HypervisorAnalyticsStore.h:43-44`） |
| B7 演示用户「5 个」 | §0.1-19 要求 10 个用户保证 k≥5；代码 10，文档两处自相矛盾 |
| B8 只链 QtCore/QtNetwork | headless 不链 QtQuick/WebEngine 已满足；但 BLE/串口传输需要 Qt6Bluetooth/SerialPort，硬删会砍掉 PBR1 通道 |
| B9 `host_arch` 字符串 | 实现同时接受字符串与数组，已兼容 |
| B11 附录 B DDL 缺列 | `source`/`retention_days` 是功能必需，不能删；应补进文档 |
| B12 `advice` 方向 | 端侧只能订阅（建议由边给），文档写反 |
| B14 `request_id` | 实现已发、契约要求；文档示例缺字段 |

## 7. 验证

- 全量 `ctest`（排除两个 UI 审计）：**93% 通过，7 项失败全部是环境性**（`uid_index_key_lifecycle`、`user_pin_session`、`card_index_matching`、`card_selects_user_only`、`privacy_settings`、`pbr_command_aead`、`runtime_models_state_files`），与改动前的失败集合一致。
- 新增 `tls_revocation` 单测 4 例通过；`hypervisor_test` 60/60；`module_manifest_v3`、`hypervisor_quality`、`sdk_devkit_sync_check` 从红转绿。
- 部署（`deploy_pi.sh` + `verify_install.sh`）需要提权，本会话沙箱禁用了 `no_new_privs`，留给用户在正常终端执行。
