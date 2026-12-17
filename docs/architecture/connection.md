# 主机与模块连接（历史版）

> **历史版说明**：以下保留文档精简前的“系统如何连接 / 技术图解”原文与插图，正文和结论不按当前实现更新，只做路径修复。文中的“最新版”等表述属于当时语境，不代表当前状态；当前实现请优先看 [架构与实现状态](README.md)、[运行时模块](../native-runtime-modules.md)、[模块包与安装模型](../module-package-model.md) 和 [部署与验收](../DEPLOY.md)。

## 系统如何连接

```mermaid
flowchart LR
    User[用户 / 触屏] --> UI[原生 Qt Quick 桌面]
    UI --> Apps[浏览器 · 文件 · 音乐 · 视频 · 电视]
    UI --> Session[连接 / 会话 / 模块管理]
    Session <-->|PBR1 / LinkIt 控制面| Bridge[控制桥 / 模块识别]
    Bridge <--> ESP[ESP32-S3 模块]
    Session <-->|固定热点 LAN：TLS 1.2+ / TCP 4580| ESP
    ESP --> Sensors[传感器 / 设备侧业务]
    Session --> Verify[包签名 / 哈希 / 架构检查]
    Verify --> Plugin[Pi 原生插件 + QML 页面]
    Plugin --> UI
```

### 两条通道，一个明确的会话

- **控制面**负责连接与模块控制，不承载业务数据或插件包载荷。
- **数据面**按模块配置固定为 BLE-only 或 LAN-only，不因为失败就静默切换另一种业务模式。
- **包传输**可以按显式配置选择认证数据通道或短期热点下载；下载路径不改变模块的业务通道。
- **就绪条件**包括身份、认证、协议和 `session_ready`。仅插上设备、打开串口或 TCP，不算完成接入。

### 原生库与外接插件不是一回事

`terminal_system`、`terminal_music`、`terminal_ui` 是随主程序启动的内置共享库，需与主程序同版发布。外接模块则通过稳定 C ABI 和 `QLibrary` 加载；模块动态库在 **Pi** 上执行，ESP 负责设备业务、数据与包提供，不执行 Pi 的 `.so`。

参见 [源码地图](../project-code-map.md)、[运行时模块](../native-runtime-modules.md) 与 [SDK 开发指南](../../module-devkit/docs/AI-CODING-GUIDE.md)。

## 技术图解

下面使用项目刚重绘的最新版插图。读图顺序建议为：**职责 → 接入 → 状态 → 插件 → 传输 → 包验证**。这些图描述源码中的机制，不表示已经重新完成所有实机验收。

### 01 / 看懂系统，先分清两条链路

![模块系统架构：Pi 运行时、Host 控制桥、认证无线业务和 Pi 侧插件](../figures/01_system_architecture.png)

**控制桥报告设备接入，认证无线通道传业务，Pi 插件承载模块功能。** 内置 `terminal_*` 共享库与可加载的外接模块插件不是同一种生命周期。

### 02 / 从识别模块到真正可用

![从 attach 到 ready：认证、包验证、信任和插件加载流程](../figures/03_pogo_handshake.png)

只有 `ready && loaded && !stopping` 时模块功能才算可用。首次信任不会因为包有有效签名就被自动略过；触点拔出也不等于无线业务结束。

<details>
<summary><strong>展开其余 6 张机制图：控制/数据、状态机、插件、策略、连接、包验证</strong></summary>

#### 控制面与数据面

![PBR1 控制面与 LAN 数据面的职责边界](../figures/02_control_data_plane.png)
> 数据面当前只有 LAN（TLS 1.2+ / 4580）可用；BLE 通道只有 GATT 分片骨架，
> 缺宿主强制的 `0xB1` 挑战应答，业务会话到不了 `session_ready`。

#### 会话状态机

![模块会话状态、触点分离、数据恢复及有序退出](../figures/04_state_machine.png)

#### 插件生命周期

![先验证和信任，再加载；先关闭页面，再同步停止和卸载插件](../figures/05_plugin_lifecycle.png)

#### 会话与插件包的传输策略

![固定 BLE 或 LAN 会话与独立插件包路径的允许组合](../figures/06_transport_selection.png)

#### 硬件逻辑连接

![Pi、控制桥与功能模块的逻辑连接，不作为针脚接线图](../figures/07_hardware_connection.png)

#### 签名模块包

![签名包的分段接收、逐层验证、信任门槛和内容寻址缓存](../figures/08_plugin_package_transfer.png)

</details>

需要完整技术说明时，阅读 [更新后的 Word 技术文档](../RaspberryPi_ESP32_Modular_Terminal_Technical_Spec.docx)。文档与图表是说明性材料，不代替实际板卡图纸、目标构建和实机验证。
