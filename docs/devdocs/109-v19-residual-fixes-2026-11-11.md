# v19 剩余项修复：peer 校验、故障联动、审计与规则（2026-11-11）

> 基准：`端边云技术方案-v2.2.docx` 2026-11-07 修订版。
> 上一轮 `83f0dab` 修完 16 项 P2；本轮修剩下的 9 项。

## 1. 修了什么

| 项 | 改法 |
|---|---|
| peer uid 校验 | `HypervisorServer` 的 `peerIsCurrentUser` 改为「root / 同 uid / `mt-hypervisor` 组成员」放行；单元移除 `--no-peer-uid-check`（方案 §4.1 的 socket 权限语义） |
| MQTT keepalive 切有线 | `MqttClient` 在 PINGRESP 丢失时写 `/run/orpi-wifi-failover/mqtt-miss`；`orpi-wifi-failover.sh` 见到该标记立即 `bring_up_wired`（方案 §0.2-8） |
| 迁移失败审计 | `UserDatabase::legacyMigrationFailed()`；`SessionManager::openDatabase` 写 `data.migrate` 审计（方案 §3.4） |
| WAL checkpoint 恢复 | `HypervisorClient` 在 `db.grant` 后启动 330 s 定时器，授权窗口结束恢复 `setAutoCheckpoint(true)`（方案 §6.5：窗口内仍不恢复） |
| devkit `--to`/`init` | `migrate` 只接受 `--to 1`（宿主当前只支持 v1），只做加字段/记录；`init` 把扫描到的字段全部写进草稿（类型未知用 `string`） |
| 重建审计时序 | `main.cpp` 把 `setAuditLogPath` 移到 `configureIdentity` 之前，聚合库重建时审计路径已就绪 |
| 删除后 refresh 重灌 | `deleteMyAnalytics` 成功后清 `lastL1OutMs_`/`lastL1OutSignature_`/`pendingRecords_`，避免立刻重灌（方案 §8.3） |
| 规则 MAD/异常 | `RuleEngine::evaluate` 增加「稳健 z 偏离 ≥3σ」异常建议（`ruleId=anomaly.z`），与绝对阈值规则并存（方案 §4.3） |
| advice 主题 | MQTT advice 主题默认按 `<device>/advice` 生成，不再依赖手工配置（附录 C） |

## 2. 验证（2026-11-11 13:3x）

| 项 | 结果 |
|---|---|
| 全量 CTest | **91/91**（148.63 s） |
| devkit | `schema_tool_test` 通过；`sync_sdk_devkit --write` 后 `--check` 7 files 通过 |
| 部署 | `deploy_pi.sh` 通过；`mt-hypervisor` 重启 PID 138927；ExecStart 已无 `--no-peer-uid-check` |
| peer 校验 | 宿主（yuanzingo，属 `mt-hypervisor` 组）连接 socket 正常，health `status=ok` |
| 契约 | `check_contracts.py --check` 退出 0 |

## 3. 仍未做（外部/硬件）

模型层（`mt-hypervisor-model`/ONNX/0.5B/`models/`）、附录 C `status`/`cmd`/`ack`、
`_orpi-device._tcp` 广播、NTP 多源 + RTC 回退、CRL/OCSP、§11.4 到达率/k 分布/补传/碰撞统计、
三台真机 + 72 h、V19-1（legacy 与 schema 冲突，P0）。
