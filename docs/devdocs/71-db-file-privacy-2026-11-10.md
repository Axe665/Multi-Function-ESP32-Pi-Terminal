# §4.4/§4.5/§4.7 第一批：用户库路径、导出、隐私开关、34007（2026-11-10）

> 对应 v2.2 §4.4（DB/File 边界）、§4.5（隐私开关）、§4.7（第 7 通道）。
> 模型层仍未动；L1-out 的实际出端与 MQTT/mTLS 留下一批。

## 1. §4.4 用户库迁移与 File API 边界

### 1.1 用户库固定 `/var/lib/orange-pi-terminal/users`

- `UserDatabase::defaultRoot()` 顺序：
  1. `ORANGE_PI_USER_DB_ROOT`（测试/部署覆盖）；
  2. `/var/lib/orange-pi-terminal/users`（存在且当前用户可写）；
  3. `AppConfigLocation/users`（开发机回退）。
- `deploy_pi.sh` 创建 `users` 与 `exports`，属主给 `$SUDO_USER`（终端运行用户），
  模式 0750；systemd 单元已有 `BindReadOnlyPaths=-/var/lib/orange-pi-terminal/users`。
- 现有开发机没有真实用户库（只有测试残留），迁移不涉及数据搬迁；
  生产首启即落在 `/var/lib`。

### 1.2 导出建议报告（宿主代理写）

- `FileApiBroker::appDataRoot("mt-hypervisor")` 固定返回
  `/var/lib/orange-pi-terminal/exports`（不可写时回退
  `GenericDataLocation/orange-pi-terminal/exports`）；
- `HypervisorClient::exportAdvice()`（QML 可调）：
  1. 校验用户库已打开；
  2. `grantWrite("mt-hypervisor", exportsRoot, 86400)`（24 h，符合方案"用户确认一次"）；
  3. 生成 `orpi.hypervisor.advice-export.v1`（只含 text/risk/confidence/metric，
     不含 userId/subject）；
  4. `requestSync("write", ...)` 经 file daemon 写盘（HV 不直接 `open()`）；
  5. 审计 `data.export`（`AuditAction::ExportData`，成功/失败都记）。
- QML：设置 → 隐私与数据 → "导出建议报告"，结果用通知横幅回显。

> 尚未做：导出前的独立确认弹窗（当前按钮即确认动作，写授权 24 h）；
> attachments 声明、L0 可携带 JSON 导出见下一批（§8.3）。

## 2. §4.5 隐私开关

新增 `PrivacySettings`（QSettings，注入 QML `privacySettings`）：

| 开关 | 默认 | 语义 |
|---|---|---|
| `personalizationEnabled` | **开** | 关闭后只本地建议，不出端 |
| `groupAnalyticsEnabled` | **关** | 群体分析；仅演示环境显式开启并写审计 |
| `l1OutEnabled` | **开** | L1-out 脱敏趋势出端 |

- `enableDemoGroupAnalytics(operatorId)` 只接受非空操作者，发 `auditRequested`
  （时间/操作者），供 §8.5 演示初始化脚本调用；
- 设置页"隐私与数据"新增三个开关 + 一句解释 + 导出按钮；
- 测试 `privacy_settings_test`：默认值、持久化、重置、空操作者拒绝。

## 3. §4.7 第 7 通道 `advice`（34007）

| 改动点 | 内容 |
|---|---|
| `NetChannels.h` | `AdvicePort = 34007`、`Advice[] = "advice"` |
| `proxy_main.cpp` | 通道表加 `base + 6` |
| `NetPolicy.cpp` | 策略 channels 增加 `advice`，走 `Purpose::Advice` |
| `NetworkGate` | `Purpose::Advice`、`adviceAllowed_`（默认 false）、`setAdviceAllowed`、字符串入口 `advice`、snapshot/restore |
| `NetworkPolicy` | app 列表加 `advice`（显示名"建议 / 模型 API"），默认 false |
| `packaging/net-egress.sh` | 本地代理端口表扩到 34001–34007 |
| `docs/networking.md` | 通道表与策略项数更新 |

语义：默认关闭；关闭时模型层走本地规则路径。宿主/ daemon 出端前必须
`networkGate.allow("advice")` 与 `privacySettings.l1OutEnabled` 同时为真。

> 已被 `88-privacy-plumbing-2026-11-10.md` 扩展：实际条件再加
> `personalizationEnabled`；三个开关经 `privacy.set` 下发 daemon，
> 群体分析默认关在出端侧真正生效。

## 4. 验证

```sh
privacy_settings_test                  # 5/5
ctest -R "network|proxy"               # 5/5
ui_responsive_touch                    # 1024×600 布局审计
```

- 用户库根：当前机器无 `/var/lib/orange-pi-terminal`，回退 AppConfig；
  部署脚本执行后首启落 `/var/lib`。
- 导出：`FileApiBroker` 需要 file daemon；无 daemon 时 `exportAdvice()` 返回错误并写失败审计。
- 34007：`net-proxy` 启动通道数从 6 变 7，策略默认 `advice:false`。

## 5. 下一批

- L1-out 实际出端：daemon `features.req`（去 min/max/subject）+ 宿主 `L1OutClient`
  （mTLS、34007、失败回退本地）；
- §4.6 telemetry `advice[]` / `confidence=low`；
- §8.3 L0 可携带导出、审计覆盖导出/删除/授权变更；
- §8.5 演示模式 5 用户同意 + 横幅；
- §4.8 磁盘满/聚合库损坏/WiFi 补传。
