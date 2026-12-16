# 啸天红外护栏 pogo 基线：历史来源说明

> 上游基线说明，不代表当前实现。当前固件结构、四种传输模式与构建方式看 [README.md](README.md)，
> 传输与安全契约看 [模块 BLE / LAN 传输路线与 BLE 数据面加密](../../../docs/design/module-ble-transport.md)。

## 来源

本目录的固件源自 GitHub PR [#75](https://github.com/Axe665/Multi-Function-ESP32-Pi-Terminal/pull/75)
（head `SomaRia-Meta:feat/xiaotian-next` @ `fa18569ff9563b0b4a7bf51ea694b163d8625d16`，
2026-12-05，已关闭未合并）。上游随附的独立面板、USB 工具与桥板身份路由候选不在本仓库交付范围内；
对应的设备直连方案已废弃并从宿主生产实现移除，本目录不再保留其代码、文档或构建入口。

## 当前形态

- 固件是标准 pogo 模块：LinkIt 握手上报 `module-transport-v1`，业务会话由共享 `module_data_service` 承载。
- 支持四种传输模式：`fixed_hotspot_lan`、`fixed_ble`、`dual_ble_first`、`dual_lan_first`；
  Kconfig、构建脚本与产物路径见 [README.md](README.md)。
- 插件包是固件内嵌的签名包 `xiaotian.ir_fence`（当前 2.1.2），宿主经 `package_get/package_chunk`
  下载并验签后安装；BLE-only 构建走 `hotspot_lan`，由 Pi 热点网关读取只读包 HTTP。
- USB 串口保留诊断、配网与记录命令；不再提供独立业务主机或 Bearer token 数据接口。

## 保留的有用信息

硬件接线、pogo 身份参数、启动/记录语义与现场验收要点已整理到
[UPSTREAM-HANDOVER.md](UPSTREAM-HANDOVER.md)。上游面板与工具的操作流程已过时，本目录不再维护。
