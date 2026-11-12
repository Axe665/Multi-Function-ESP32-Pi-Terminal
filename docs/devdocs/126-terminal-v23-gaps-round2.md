# 端侧 v2.3 差距修复（第二轮，2026-11-13）

第一轮（devdocs 125）后复核发现部分项未真正生效或引入回归，本轮修正。
「两台无头无接入链路」按要求暂缓；模型层不在范围。

## 已修

| 项 | 问题 | 改动 |
|---|---|---|
| device-key 权限回归 | 125 改成 0600，宿主（普通用户）读不到共享 key → hello HMAC 对不上，全链路断 | `HypervisorIdentity.cpp` 恢复 **0640**（`ReadOwner|WriteOwner|ReadGroup`），与 `install-hypervisord-system.sh:28` 的 `root:mt-hypervisor 0640` 一致 |
| 证书续期不生效 | 续期写 `certFile+".renewed"`，启动不读，重启回退旧证书 | `L1OutClient` 续期成功**直接替换原证书**（先备份 `.bak`） |
| 吊销后无限重连 | keepalive 断开后 OutboxSender 下一拍又连 | `MqttClient` 加 `revoked_` 熔断：吊销命中后 `connectToBroker` 直接拒绝；`setConfig`（重新配对/换证书）时清除 |
| headless_memory 门禁必红 | CMake 传构建目录，脚本要可执行文件 | `CMakeLists.txt` 改传 `$<TARGET_FILE:orange_pi_terminal_headless>` |
| 迁移失败无审计 | 仅 `qWarning` | `UserDatabase` 迁移失败记 `AuditAction::MigrateData`（result=failed） |
| db.grant 无模块级限定 | 授权回填该用户全部模块 7 天 | `ReadOnlyDb::recordsSince` 增加 `moduleId`（0=全部）；`dbGrant` 支持可选 `module_id` |
| 交付缺 avahi-utils | 配对/mDNS 发现依赖，两条交付路径都没提 | `build_scripts/deploy_pi.sh` 启动时检查并提示 `apt install avahi-utils` |
| deb 不含 HV | deb 装完没有 `mt-hypervisor` 单元 | `deb-packaging/debian/stage-deb.sh` 补 `mt-hypervisor.service/socket`、`sysusers.d` 与 `/opt` 路径 drop-in |

## 保留/说明

| 项 | 说明 |
|---|---|
| CI UI 审计在 6.4.2 下 SKIP | `run_ui_audit.py` 对 Qt<6.5 显式返回 77（6.4.2 的 QQuickLayout resize 崩溃是 Qt 缺陷）；目标机 6.5.3 可跑 |
| 证书存放 `~/.config` | 用户级部署（deb 的 user unit）与 root 级部署路径不同，按 125 的例外口径保留 |
| 规则文件 JSON | 实现为 JSON，文档写 YAML；建议文档改口 |

## 验证

- 交叉编译（aarch64 / Qt 6.5.3）**通过**（verify-sdk 11 项就绪）
- 本轮改动集中在 hypervisor/core/security 与打包脚本，未改协议

## 工具链备注

主仓库 `dist/` 清理时误删了已解压的 SDK；已按 `toolchain/qt-6.5.3-aarch64/sdk/README.md`
从 `artifacts/sdk/*.tar.zst` 重新解压，并补齐：
- `dist/sdk/{qt653-arm64,host-qt}` 符号链接
- `host-qt/bin/moc` → `../libexec/moc`
- 从运行时包 `orpi-qt653-pi3.tar.zst` 合并 `plugins/`（dev 包不含插件）
