# 啸天红外护栏接入记录（2026-11-23）

本轮把「红外护栏」做成**设备直连模块**接进终端并跑通，同时把这条路径抽成
数据驱动的通用机制。结论先说：**桥板固件不用再改；以后加同类模块，宿主
代码也不用改**，只要放一个 `pages/<模块>/` 目录 + 模块自报 `business_adapter`。

---

## 一、为什么不能走标准插件路径

标准模块插件跑在 `orange-pi-worker@.service` 里，沙箱写死
`PrivateNetwork=yes`；`network_request` 也只放行公网、显式拒绝 `192.168/16`。
啸天模块的业务面是它自己在局域网监听的 HTTPS 8443（证书指纹钉扎 + token），
天生进不了这个沙箱。所以数据只能由宿主进程直连拉取，再回灌给 QML。

参考实现是 `projects/xiaotian-pogo/`（`MODULES.md` 已把它定义为独立产品而
非模块包，原因同上）。

---

## 二、机制：设备直连（DeviceDirectPolicy）

### 判定

模块在 `attach` 的 `module_config` 里同时给出：

```json
{ "schema": "module-transport-v1",
  "business_adapter": "xiaotian_https_v2",
  "https_port": 8443,
  "transport_mode": "device_https",
  "package_transport": "data",
  "module_instance": "xiaotian-<mac>" }
```

只要 `business_adapter` 非空且 `https_port` 合法，`DeviceDirectPolicy::declared()`
即判为设备直连。**判据只看取值是否自洽，不认 module_id、不认模块名。**

### 会话

```
attach → DirectModuleParts{title, icon, pageUrl, model} → PageProvider 登记
       → 状态 attached → ready（不等传输协商、不要 profile/token）
```

- `SessionStateMachine` 新增 `deviceDirect` 构造参数：`attached→ready` 这条边
  **只对直连会话开放**。插件模块仍必须走下载/校验/加载（否则「跳过验证直接
  ready」会变成合法迁移，`runtime_test` 当场抓到）。
- PBR 看门狗跳过直连会话：它的数据面在模块自己的 HTTPS 上，PBR 只载控制面，
  按 `lastSeen` 判超时会把稳定可用的模块打成「正在重连」并连带关掉页面。
- 重复 `attach` 幂等（模块每秒上报一次触点状态），触点重吸附可恢复 ready。

### 页面

`pages/<模块>/` 一个目录就是全部：

```
pages/xiaotian/
├── channel.json      adapter / 页面 / worker / 命令映射 / data_schema
├── ModulePage.qml
├── components/       MetricTile / TrendChart / StateBadge（模板统一语言）
└── worker.py         设备侧拉数据的脚本（stdin 命令 / stdout 事件）
```

安装到 `share/orange-pi-terminal/pages/`，宿主启动扫一遍按 `adapter` 建索引。
**页面不进 qrc**：`qt_add_qml_module` 会把 `QML_FILES` 的目录前缀剥平，
页面里 `import "components"` 就找不到组件；标准模块页本来也是本地文件 URL
（`ModuleManager::page()` 用 `fromLocalFile`），这里保持一致。

`Main.qml` 里原来那段 `xiaotian-` 专用分支已删——所有模块页走同一条
`pageProvider.page() + pageProvider.model()` 路径。

---

## 三、本轮修掉的坑（都不是「啸天专属」）

| 症状 | 根因 | 修法 |
| --- | --- | --- |
| 页面报 `No such file or directory` 但资源确实打进去了 | qrc alias 被剥成 basename，`xiaotian/` 前缀没了 | 页面改走本地文件 URL（安装为数据文件） |
| 卡片永远灰、点不开 | 没有 profile → `缺少预置模块配置/认证信息` | 直连路径不要求 profile/token |
| 卡片每秒「正在重连」 | 直连会话被 PBR 看门狗判超时 | 看门狗跳过 `direct` |
| 会话被反复拆建 | 重复 attach 时 `transport_mode` 宿主值 `device_https` 与模块自报 `fixed_hotspot_lan` 不同，被判「配置已更新」 | 直连会话重复 attach 直接幂等返回 |
| 页面只剩标题、内容全空 | `Flickable` 里放 `ColumnLayout`（Flickable 不是 Layout 容器），整列高度塌成 0 | 回到 `ColumnLayout{anchors.fill}` + 建议区 `fillHeight`+`minimumHeight` |
| 建议永远「生成中…」 | ① `onAdviceCompleted` 要求回调 moduleId 严格等于绑定值，daemon 本地规则建议回 0；② 按 `<record>.` 前缀过滤，metric 命名不带前缀 → 收到 0 条；③ 没有任何超时 | ① moduleId 为 0 时接受；② 收窄为空则退回全集并打印被丢弃的 metric；③ 45 s 超时兜底 |
| 建议链路 `db.grant failed: NOT_AUTHORIZED` | 手工部署漏了 `/var/lib/orange-pi-terminal/users`，终端回退到 XDG 目录，daemon 只认系统根 | 建目录并把用户库迁过去（`deploy_pi.sh` 本来就会建，手工 rsync 部署时容易漏） |
| worker 崩了只有一个「已退出」 | stderr 没人读 | `readyReadStandardError` 转发到日志与页面 message |

---

## 四、验证记录

在真机（Pi 4 + 1024×600 + 模块 0x51 + 桥板透传固件）上逐项走通：

| 项 | 证据 |
| --- | --- |
| 桥板不改、模块自报即接入 | 日志 `Device-direct module ready: xiaotian-d885acddb3b8 id= 81 adapter= xiaotian_https_v2`（`sdkconfig` 仍是花盆的 `CONFIG_PBRIDGE_MODULE_ID=80`，说明 module_id 来自模块自报） |
| 卡片入口 | 首页第一张「红外护栏 / 已连接」，可点开 |
| 页面渲染 | 标题 + 状态徽章（检测到遮挡）+ 4 张指标卡 + 趋势 + 三个操作按钮 + 建议区，1024×600 内无裁切 |
| 实时数据 | 副标题「实时连接 · 固件 2.1.0 · 触点帧 8827 · 已运行 148 分钟」；卡片 监测中 / 0 次 / 被遮挡 GPIO 4 / 89%（电量来自桥板 MAX17043） |
| 启停 | 点「启用监测」→ 模块 `enabled=true, mode=monitoring`，卡片同步变「监测中」，按钮变「停用监测」 |
| 记录落库 | 点「记录一帧」→ 日志 `forwardRecord: sample.ir_fence helloDone= true connected= true`，趋势图出现数据点，页脚「已记录一帧」 |
| 模块用户配对 | 写入走 `ModuleDataApi`（moduleId 81 + instance + 当前登录用户作用域），并实时转发 daemon |
| 建议链路 | 点「生成建议」→ 日志 `advice page: request module= 81 record= sample.ir_fence` → `advice page: completion module= 81 bound= 81 pending= true items= 0 error= NO_ADVICE`，页面显示「暂无建议」（不再是卡死的「生成中…」） |
| hyper 架构 | `hypervisor client: connected (user=06ff…)` + `forwardRecord` 的 `helloDone/connected` 均 true；`db.grant` 不再被拒 |
| 回归 | 全量 ctest 串行 102 通过；仅 `music_http_seek_clock` 与 `shared_runtime_install` 失败（宿主 libjxl 0.12 vs ffmpeg 需 0.13，既有环境噪声）；`ui_responsive_touch`、`ui_highdpi_touch` 均通过 |

---

## 五、以后加模块怎么做

见 [`docs/DEVICE_PAGES.md`](../../docs/DEVICE_PAGES.md)。一句话版本：

1. 模块固件 `module_config` 里加 `business_adapter` + `https_port`（+ 可选 `transport_mode: device_https`）；
2. 新建 `pages/<目录>/`，写 `channel.json`（adapter 与固件逐字一致）+ `ModulePage.qml`；
3. 需要历史/建议就在 `channel.json` 里写 `data_schema`；
4. `cmake --install` 后重启服务即生效，**宿主代码与桥板固件都不动**。

---

## 六、遗留

- 模块的红外探头当前空接（GPIO 4 读到低电平），固件如实报 `state=blocked`，
  页面显示「被遮挡」。要区分「真的被遮挡」与「探头没接」需要固件侧增加
  上电自检位（`sensor_present`），属于模块固件改动，不在本轮范围。
- 建议引擎对这条模块当前返回 `NO_ADVICE`：采样条数少、`changes` 长期为 0
  （探头恒定 blocked，没有状态跳变），规则不触发。链路本身已验证可用。
- 手工 rsync 部署会漏 `deploy_pi.sh` 里的 `/var/lib/orange-pi-terminal/users`
  与 `/var/lib/orange-pi-terminal/exports`，务必用官方脚本或补齐目录。

---

## 七、后续重构（同日，A/B/C 三个阶段）

上面第二节描述的是**第一版**（宿主内置页面 + Python worker + `pages/` 目录）。
当天下午按「和花盆/SDK 的底层连接逻辑差得太多」的意见重做了三件事：

### A. 去掉 Python，改进程内 TLS

`HttpDeviceClient`（`pi_terminal/src/net/`）：QSslSocket + VerifyNone 握手 + 在
**请求体写出之前**比对 SHA-256(DER) 指纹，与 `HotspotLanTransport` 同一套信任
模型，应用层换成 HTTP JSON-RPC。`worker.py` / `node_client.py` 删除，Pi 上不再
需要 python3 运行时。实测 `device channel started (in-process TLS) … pin= 2aeb8ac1…`，
worker 进程计数 0。

### B. 页面与数据改成标准插件包

- `pi_terminal/modules/xiaotian/`：`manifest.json` + 插件 `.so`（`pi_module_*`
  ABI v3）+ `qml/`，install 到 `modules/xiaotian-81/`；
- `ConnectionManager` 在直连会话里按 `module_id` 找到预装包，走标准
  `ModuleManager` 加载（manifest 校验 → worker 沙箱 → 页面注入）；
- 插件用宿主 `network_request` 拉数据（worker 沙箱无网络），`emit_event("status")`
  上行 → `pages_.update` → `sessionModel.data`；
- `AppNetworkBroker` 新增设备白名单（精确 host:port + 指纹钉扎，命中后直连
  不走本地代理）；
- `ModulePageHost` 注入 `moduleAction`（manifest.actions 的唯一下行通道）；
- 删掉 `pages/`、`IRController` 的页面装配分支与 `Main.qml` 的特判。

### C. SDK 补设备直连数据面组件

SDK 原有的 `module_data_service` 是裸 TCP（LAN 无 TLS、BLE 无 0xB1 挑战应答），
在强制 TLS + 指纹钉扎的 Pi 上过不了 `session_ready`。新增
`sdk/esp-firmware/esp/shared/module_device_https/`：

- 自签 ECDSA P-256 证书 + 32 字节 token，首次启动生成并持久化到 NVS；
- HTTPS `POST /v1/rpc` + Bearer token；内置 `status`/`provision`/`set_wifi`，
  业务状态与命令交给模块回调；
- 暴露 `fingerprint()` / `token()` 供 Pi 配对；CN 取 `module_instance`；
- 用 ESP-IDF 5.5.4 / esp32s3 编译验证通过，同步进 SDK（`sync_module_devkit`
  的 mappings 加一对，`--check` 通过），配 `docs/DEVICE-DIRECT.md`。

### 踩到并修掉的坑（都是「静默失败」型）

| 症状 | 根因 |
| --- | --- |
| 卡片「连接失败」，日志 `ATTACH_REJECTED` | 常驻 worker 在宿主重启后带着上次的 handle，`attach` 直接返回「already attached」；改成先 detach+destroy 再建 |
| 插件每个请求都 `application network access denied` | 网络授权只在 `launch()` 里同步；设备直连模块的轮询在页面打开前就跑，改成卡片一出现就同步 |
| 插件 `destination is not public` | broker 的 appId 是 **session（instance）**，白名单却按 packageId 登记 |
| 插件 `Proxy denied connection` | 白名单目标还要过本地代理，代理按公网策略拒私网；改为白名单目标直连 |
| 插件 `SSL handshake failed: host name did not match` | QNAM 默认校验主机名；直连请求要 VerifyNone 再自己比对指纹 |
| 插件 `Socket notifiers cannot be enabled or disabled from another thread` | 插件在自建线程里调同步 IPC；改为宿主 `action("sync")` 驱动 |
| `manifest incompatible` | `host_arch` 写成 `aarch64`，而 `QSysInfo` 在 Linux ARM64 上返回 `arm64` |
| 页面只剩标题、下半截空白 | ① 宿主 `moduleLoader` 高度用 `childrenRect`（容器←页面循环依赖，塌到 ~280）；② 页面在 Flickable 里用 `ColumnLayout`（高度算成 0） |
| `Cannot assign to non-existent property "visible"` | `ShapePath` 不是 Item，没有 `visible`；可见性要放在外层 `Shape` |

### UI

页面重做为「光束主视觉 + 4 张带强调条的指标卡 + 操作行 + 历史/建议双栏」。
主视觉用 `QtQuick.Shapes` 画一束红外光：未启用是暗虚线、监测中是亮实线加
流动光点、遮挡时光束断开变红并画出挡板；动画绑在 `visible` 上，不可见即停。
颜色全部从 `hostTheme` 派生，不引入主题外色值。
