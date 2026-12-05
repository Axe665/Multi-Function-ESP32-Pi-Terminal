# HyperVisor 集成轮次收尾（2026-11-09）

本文件是上下文压缩前的收尾快照：记录本轮新增的 HyperVisor 代码、宿主/QML/systemd/outbox 集成、验证结果和未做事项。  
事实以代码与 [55-hypervisor-skeleton-2026-11-09.md](55-hypervisor-skeleton-2026-11-09.md) 为准。

## 1. 本轮新增

### HyperVisor skeleton

- 独立 `hypervisord`（Qt Core/Network，不依赖 SQLCipher/用户库）。
- UDS + `u32le 长度 + JSON`，帧上限 64 KiB。
- `hello/record/advise/health`，固定错误码。
- 单连接绑定一个不透明 `user_id`；内部只保存 SHA-256。
- `record` 数值字段拍平、24h 窗口、5min 原始 + 1min 桶、5m/1h/24h 特征。
- 规则 JSON、默认 6 条血压演示规则、cooldown、无命中 `NO_ADVICE`。
- `IAdviceModel` / `RuleAdviceModel` 抽象；当前建议仍走规则，未加载 ONNX。
- `ServerSideAggregator`：k≥5、只写匿名 `orpi.telemetry.v1` outbox。

代码：

```text
pi_terminal/src/hypervisor/
pi_terminal/src/core/HypervisorClient.{h,cpp}
pi_terminal/qml/HypervisorAdviceView.qml
pi_terminal/config/hypervisor-rules.default.json
pi_terminal/tests/hypervisor_test.cpp
pi_terminal/tests/hypervisor_integration_test.cpp
```

### 宿主与 QML

- `TerminalApplication` 持有 `HypervisorClient`，启动时自动复用 systemd socket 或 spawn 本地 daemon。
- 登录后按 `activeUserId` hello；登出断开。
- “用户与权限 → 健康建议”页面显示连接状态/建议；打开时尝试刷新。
- 刷新时从当前用户库取最近 24h `module_records` 推给 HV，再 `advise`。
- `UserDatabase::queryModuleRecords` 的 `record` 参数允许为空，表示该模块全部记录。

### systemd

- 系统级 `DynamicUser` 单元：`hypervisord.socket` / `hypervisord.service` / `hypervisord.sysusers.conf`。
- 系统级安装脚本：`pi_terminal/packaging/install-hypervisord-system.sh`。
- 用户级单元已在本机实际启用：`~/.config/systemd/user/hypervisord.socket|service`，socket `/run/user/1000/orpi-hypervisor.sock`，0600，同 UID。
- 系统级单元**尚未安装/enable**：`orpi-hypervisor` 组不存在，`/usr/libexec/.../hypervisord` 未安装；需要 root 密码。

### 训练交付

桌面已有：

```text
/home/yuanzingo/桌面/orpi-hypervisor-training-2026-11-09/
/home/yuanzingo/桌面/orpi-hypervisor-training-2026-11-09.tar.gz
```

包含训练说明、PyTorch→ONNX 模板、C++ 接口头、规则、合成样本、metadata 示例、requirements、checksum。

## 2. 验证结果

| 项 | 结果 |
|---|---|
| `hypervisor_test` | 17/17 |
| `hypervisor_integration_test` | 4/4 |
| `module_records_test` | 12/12 |
| `pairing_ui_test` | 10/10 |
| `login_qml_test` | 15/15 |
| `orange_pi_terminal` / `hypervisord` 构建 | 通过 |
| 用户级 systemd health | `{"status":"ok","protocol":1,"rules":6}` |
| systemd fd 3 activation | 手工 LISTEN_FDS 传参通过 |
| k≥5 outbox | 5 用户手动端到端产生 `orpi.telemetry.v1` |

未做完整全量 CTest；未在 Pi 3B 实测。

## 3. 未做事项

### 系统级部署

- 未创建系统组 `orpi-hypervisor`。
- 未安装系统级 units 到 `/etc/systemd/system`。
- 未安装 `/usr/libexec/orange-pi-terminal/hypervisord` 与 `/usr/share/.../rules`。
- 未 enable 系统级 `hypervisord.socket`；当前只有用户级服务 active。
- 未在 Pi 上验证 DynamicUser/socket 组权限。

### HyperVisor 功能

> 2026-11-10 更新：假名（device_salt/HMAC）、`appAdvice`、1 h 去重、7 天基线回填已完成，
> 见 `65`/`66`。本清单保留为历史快照。

- 未接 File API；只接收宿主推送的 record。
- 未做持久化；重启清空 24h 窗口。
- 未做 batch record；客户端回填最多 500 条。
- 未做全局 series/user 上限、背压、速率限制。
- 未做用户删除/清空数据后的 HV 内存失效。
- 未做规则热加载/管理页/规则编辑。
- 未做 IPC token/远程鉴权；只有 UDS peer UID 或 systemd socket 组权限。
- 未做多实例/多设备并发协调。

### server-side / outbox

- 未接边侧网络：无 mTLS/MQTT/HTTP 拉取/ack/重试/轮转。
- 未实现真实 HMAC 主体假名；`pseudonym:"hmac16"` 仍是契约字段。
- 未生成集体化建议；只输出趋势聚合。
- outbox 文件未加密/签名，未做保留期。

### QML / 客户端

- 健康建议页只验证了连接/空建议状态；未用真实 `module_records` 跑出建议卡片。
- 未把建议嵌进血压模块页。
- 模块写入新数据后页面不会自动刷新；需重开或点“刷新建议”。
- 客户端只有简单 400ms 重连，没有指数退避/守护进程自动重启。
- 没有 `HypervisorClient` 专门单测；“真实用户库 → 客户端 → HV → QML”未做端到端断言。

### ONNX / 训练

- 旧方案曾训练 10 个 per-metric + 1 个 15 KB generic 模型；**均已作废并从模型包删除**。
- 新方案（算法层 + 单一 shared 模型，FP32 目标 70–100 MB、Pi 3B 硬上限 50 MB（INT8 部署））见 61；尚未实现。
- 未实现 `OnnxAdviceModel`、模型 registry、metadata/SHA256/feature-order/opset 校验、低置信度回退。
- 旧 15 KB 模型的 holdout/评估只作为历史记录，不再作为交付模型。
- 未使用真实数据、人工复核标签、评估报告；未做模型版本目录、灰度、回滚。
- 未完成 ROCm/780M 实测；选 CPU，理由见 59。

### Pi 3B / 性能

- **2026-11-10 标注：P0 硬化轮次按要求不做树莓派实测**，下列各项全部延后
  （见 `docs/devdocs/63-p0-hardening-2026-11-10.md`）。
- 未测 DB 写入 p95、HV RSS、5min 批次 <100 ms。
- 未测 ARM64 构建、SQLCipher 3.4.1、microSD I/O、断电恢复。
- 未测 Pi 上 systemd DynamicUser。

### 工程

- 工作树未提交。
- `SecurityService::exportEncrypted` 仍保留 history-only 旧接口，UI 不再使用，未清理。
- 全量 CTest 未跑完（大量 target 未构建）。

> 其中「系统级单元尚未安装/enable」已被 79-system-service-enable-2026-11-10.md 取代（`hypervisord.socket` 已 enabled + active）；其余未做项仍成立（2026-12-06 复核）。
