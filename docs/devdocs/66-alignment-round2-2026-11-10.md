# 差距矩阵推进记录（2026-11-10 第二轮）

> 对应 `Pi-Terminal-HyperVisor-差距与清单-v2-2026-11-10.md` 的 1.1/1.3/1.7/1.10。
> 本轮仍未动模型层。

## 1. 已完成

### 1.1 进程与部署

| 项 | 结果 |
|---|---|
| 系统级 hypervisord 安装 | ✅ 组 `orpi-hypervisor`(984)、`/usr/libexec/orange-pi-terminal/hypervisord`、规则、sysusers、socket/service 全部安装 |
| 系统级 socket 实测 | ✅ `systemctl start hypervisord.socket` → DynamicUser service 由 socket 激活；root 连接 `health` 返回 `identity.ready=true`、`salt_path=/var/lib/orpi-hypervisor/device-salt`、`rules=6` |
| socket 权限 | ✅ `srw-rw---- root orpi-hypervisor /run/orpi-hypervisor/hypervisord.sock`（0660） |
| 当前会话 | ⚠️ `usermod -aG orpi-hypervisor yuanzingo` 已执行，但**当前登录会话的进程组未刷新**（`id -nG` 不含该组，`sg` 连接被 EACCES）。因此系统级 socket 已 **stop + disable**，避免宿主优先连系统 socket 失败导致 HV 不可用 |
| 用户级 | ✅ 已停服务 → 替换 `~/.local/bin/hypervisord` → 启动；health 带 `identity`，salt 在 `~/.local/state/orange-pi-terminal/device-salt` |

**重新登录后启用系统级**：

```sh
sudo systemctl enable --now hypervisord.socket
systemctl is-active hypervisord.socket
ls -l /run/orpi-hypervisor/hypervisord.sock      # 0660 root:orpi-hypervisor
```

### 1.1 单元修正（方案 §4.1）

- `PrivateNetwork=yes` 与"走 34007 本地代理"矛盾（独立 netns 会隔离 127.0.0.1）：
  改为 `IPAddressDeny=any` + `IPAddressAllow=localhost`；
- `RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6`（否则回环也连不上）；
- `BindReadOnlyPaths=-/var/lib/orange-pi-terminal/users`（DB 只读直连落地后生效）；
- `ExecStart` 增加 `--state-dir /var/lib/orpi-hypervisor`。

### 1.3 / 1.7 基线、回填与二次脱敏

- 新增 `backfill` 通道：实时 record 仍限 24 h，历史点允许 7 天；`FeatureStore` 与
  `HypervisorEngine` 两处窗口校验一致；去重表与分钟桶都扩到 7 天。
- 宿主 `refresh` 改为拉 7 天，超过 24 h 的点自动带 `backfill=true`。
- 契约 `telemetry.v1` `1.0.0-draft.3`：`aggregates[].subjects`（前 8 hex，仅边内去重）。
- 聚合器输出排序后的 8 hex 前缀；`mean` 保持 1 位小数。

## 2. 验证

```sh
# 用户级 health（新二进制）
python3 /tmp/hv_health.py /run/user/1000/orpi-hypervisor.sock
# 系统级（重新登录、enable 之后）
python3 /tmp/hv_health.py /run/orpi-hypervisor/hypervisord.sock
```

- `hypervisor_test`：**25/25**（新增 `backfillFeedsSevenDayBaseline`、`engineAcceptsBackfillFlag`、subjects 格式断言）。
- 契约：`check_contracts.py --check` 通过。
- 全量 CTest：**82/82**。

## 3. 未完成（下一批）

| 矩阵项 | 状态 |
|---|---|
| 1.2 hello 签名 `{session,uid,exp,sig}` | ❌ 未做 |
| 1.2 IPC 分片 | ❌ 未做 |
| 1.3 DB 只读直连（短时只读密钥、审计） | ❌ 未做 |
| 1.3 daemon 侧 schema 复核 | ❌ 未做 |
| 1.3 analytics.db 三表 / 保留期 | ❌ 未做 |
| 1.5 File API | ❌ 未做 |
| 1.6 L1-out 出端 / 隐私开关 | ❌ 未做 |
| 1.7 telemetry `advice[]` / confidence=low | ❌ 未做 |
| 1.8 34007 + NetworkGate Advice | ❌ 未做 |
| 1.9 分级 / 删除权 / 文本二次过滤 | ❌ 未做 |
| 1.10 单调时钟 / 磁盘满 / 聚合库重建 | ❌ 未做 |
| 1.11 headless / 10 用户 / Mock | ❌ 未做 |
| 1.12 64 架构图更新 | 🟡 部分（65 已更，64 待重绘） |

> §4.1 的 hello 会话签名与 IPC 分片已由 `67-ipc-parity-2026-11-10.md` 完成（1.2 项）；
> §4.2 的 DB 只读直连已由 `68-db-readonly-2026-11-10.md` 完成（1.2 项的直连部分）；
> 设备聚合库已由 `69-analytics-store-2026-11-10.md` 完成；
> 残余（payload 复核、单调时钟、共享 device-key、mt- 路径）由 `70-alignment-residuals-2026-11-10.md` 完成。
