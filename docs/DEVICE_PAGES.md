# 设备直连模块（宿主侧实现说明）

> **已废弃，仅供历史参考。** 宿主的设备直连路径已移除，本文中的页面发现、配对文件、`DeviceDirectPolicy`、`HttpDeviceClient` 和相关头文件都不再存在；`module_device_https` 组件也已删除。当前模块只使用标准签名包，口径见 [module-package-model.md](module-package-model.md)，保留原因见 [legacy-module-paths.md](legacy-module-paths.md)。

本文档描述**终端侧**如何接入「自带 HTTPS 数据面的模块」。模块侧怎么写看
[`module-devkit/docs/DEVICE-DIRECT.md`](../module-devkit/docs/DEVICE-DIRECT.md)。

> 早期版本走的是 `pages/<模块>/` 目录 + 宿主内置页面 + Python worker，那条
> 路径已经在重构中删除。现在**页面与数据都走标准插件包**，与花盆等插件模块
> 同一条路。

---

## 一、链路

```
模块固件                     桥板                 Pi 宿主
─────────────────────────────────────────────────────────────────────
UART1 (LinkIt v2.1 帧)
  └─ module_config ────────► 透传 ──► PBR1 ──► ConnectionManager::attach
     {business_adapter,                          │
      https_port}                                ├─ DeviceDirectPolicy 判定
                                                 │   → s->direct = true
                                                 │   → 状态 attached → ready
                                                 │
HTTPS 8443 (自签证书)                            │
  └─ POST /v1/rpc ◄──────── 插件 network_request ┘
      ▲                        （宿主 broker 代发）
      │                              │
      └── status JSON ◄──────────────┘
                                     │
                     emit_event("status") ──► ConnectionManager
                                     │            → PageProvider::update
                                     ▼            → sessionModel.data
                                  插件包里的 QML 页面
```

**桥板不认 `business_adapter` 的取值**，只做帧校验与透传 —— 所以换模块不用改
桥板固件，这是硬约束的落点。

---

## 二、宿主侧的四个部件

| 部件 | 作用 |
| --- | --- |
| `DeviceDirectPolicy`（`src/core/DeviceDirectPolicy.h`） | 只看 `module_config` 里 `business_adapter` 是否非空、`https_port` 是否合法；命中即判为设备直连，不认 module_id |
| `ConnectionManager::attach` 的直连分支 | 找预装插件包（`<moduleRoot>/<任意>/manifest.json` 里 `module_id` 匹配）→ 把配对文件的四要素写进 `profile` → 走 `loadVerified` 标准加载链 |
| `AppNetworkBroker` 设备白名单 | 按 `(session, host, port)` 精确登记 + 证书指纹钉扎；命中后**直连不走本地代理**（代理只服务公网出口），并在 `sslErrors` 里比对指纹，不符立即 abort |
| `ModulePageHost::moduleAction` | 模块页唯一的写入口：页面调 `moduleAction.trigger("enable")` → `ConnectionManager::action` → 插件 `pi_module_action` |

预装包随宿主一起发布，安装到
`<prefix>/lib/orange-pi-terminal/modules/<模块目录>/`，由 CMake 的
`modules/<模块>/CMakeLists.txt` 负责打包（manifest + `.so` + `qml/`）。

---

## 三、认证与信任

1. 模块首次启动生成 ECDSA P-256 自签证书与 32 字节 token，存 NVS；
2. Pi 现场配对时调 `provision`，把 `{device_id, token, pin_sha256, port}` 写进
   `AppConfigLocation/<device_file>`（权限 0600）；
3. 之后 Pi 用这四要素连设备：TLS 握手（VerifyNone）→ **比对证书指纹** →
   比对通过才发请求，`Authorization: Bearer <token>`；
4. 指纹不符：插件侧拿到 `PIN_MISMATCH`，宿主侧 broker 直接 abort，请求体
   一个字节都不出去。

配对文件丢了模块就离线，**不存在明文回退**。

---

## 四、加一个新模块要做什么

1. 固件用 `module_device_https` 起 HTTPS 服务，`module_config` 自报
   `business_adapter` + `https_port`；
2. 新建 `modules/<模块>/`：`manifest.json` + 插件 `.so`
   （`pi_module_*` C ABI，`abi_version: 1`；配套 `platform_api: 2`、
   `min_host_api: 3`——**`abi_version` 与 `min_host_api` 是两个不同的数**，
   写错任何一个都会被 `ModuleManager::loadVerified()` 拒载。数据用
   `network_request` 拉，`emit_event` 上行）+ `qml/` 页面；
3. 在 `pi_terminal/CMakeLists.txt` 里 `add_subdirectory(modules/<模块>)`；
4. 配对文件按第三节的格式放进用户配置目录。

**宿主 C++ 不用改，桥板固件不用改。** 宿主的四条通用机制（判定、装配、
白名单、动作通道）对任何设备直连模块都成立。

---

## 五、已知限制

- 弹窗可视区（约 280px）比页面自然高度小，模块页**必须自己滚动**：
  Flickable 里放 `Column`（不是 `ColumnLayout`，后者在 Flickable 里高度会算成 0），
  子项给显式 `height`。
- 插件不能自建线程调 `network_request`（同步 IPC，跨线程会触发
  `QSocketNotifier` 报错）；轮询节奏由宿主的 `action("sync")` 驱动。
- 设备白名单只接受 IP 字面量，不接受主机名（否则 DNS 解析会绕过白名单）。
