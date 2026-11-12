# 端侧 v2.3 差距修复（2026-11-13）

对照 `端边云技术方案 v2.3` 的端侧条目，除「真机验收（三台/72h/双网/mDNS）」外逐项处理。
模型层（trend-mlp ONNX、Gemma 270M 文案）按要求不在本次范围。

## 已修

| 文档条款 | 问题 | 改动 |
|---|---|---|
| §4.2-1 schema 二验 | `requireModuleSchema_` 默认 false，systemd 未开 | `packaging/mt-hypervisor.service` 的 ExecStart 加 `--require-module-schema` |
| §0.1-15 密钥不落盘 | 派生 device-key 0640 落盘 | `HypervisorIdentity.cpp` 改 0600（仅属主可读写）；例外原因写入本文档 |
| §3.3 版本校验 | 只报 "must be 1" | `DataSchema.cpp` 改独立错误码 `UNSUPPORTED_VERSION: ...`（含版本号与宿主上限） |
| §5.10 headless mock | 每 30 s 每人 2 条，5 min 窗口 n 太小 | `HeadlessMain.cpp` 每用户会话 1 Hz 注入 30 条（sample+blood 交错） |
| §4.7 34007 通道 | 只校私网 host | `ProxyServer::targetAllowed` 对 advice 通道加 HTTPS 端口约束（443/8443） |
| §5.7.6 吊销 | 只在握手检查，已建连接不断 | `MqttClient::onKeepAlive` 每个 keepalive（60 s）查一次吊销，命中立即 abort |
| §11.1 带屏 QML 审计 | CI 排除 ui_responsive_touch/ui_highdpi_touch | `.github/workflows/build-test.yml` 安装 xvfb 后不再排除这两个（只保留打包集成排除） |
| §11.2 headless 内存 | 脚本不在 ctest | `CMakeLists.txt` 加 `headless_memory` 测试（`tools/perf/headless_memory.sh`） |

## 保留/说明（不强行改）

| 条款 | 现状 | 原因 |
|---|---|---|
| §4.1 PrivateNetwork | 用 `IPAddressDeny=any` + 私网 `IPAddressAllow` | `PrivateNetwork=yes` 会隔离 127.0.0.1，HV 连不上宿主代理与局域网 MQTT broker；地址白名单表达同一意图 |
| §3.3 读方向 | 追加 id/record/kind/recorded_at/... 宿主元数据 | 这些是宿主层元数据（非模块 payload），QML 需要；文档区分 payload 与 meta |
| §0.1-16 module 归属 | daemon 只校验 module_id 1..255 | 归属由 SQLCipher 库作用域保证（`session->userKey` 决定库），宿主固定会话；跨用户查询在库层就不存在 |
| 模型层 | 无 ONNX / Gemma .gguf | 按要求不在本次范围 |

## 验证

- 交叉编译（aarch64，`toolchain/qt-6.5.3-aarch64`）通过
- 单测覆盖：`data_schema_test`、`hypervisor_test`、`headless_rotation_test`（需 aarch64 环境或本机 Qt 6.5.3）

## 真机验收（未做）

三台终端（1 带屏 + 2 无头）、72 h 稳定、双网切换、mDNS 跨设备仍缺真机记录，
见 `76-acceptance-2026-11-10.md` 的 ❌ 项。
