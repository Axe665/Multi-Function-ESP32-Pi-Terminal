# 设备页（pages/<模块>/）约定

本文档写给**接入新模块的人**。目标只有一句：**加一个模块 = 放一个目录，宿主代码一行不改。**

桥板固件不用改（它只做几何/帧透传，不认 `module_id` 的业务取值）；宿主也不用改
（它只按模块自描述装配）。需要动的只有两处：模块固件里的 `module_config`，和
本目录下的页面文件。

---

## 1. 什么时候用设备页

模块的业务面有两种形态：

| 形态 | 数据面 | 宿主怎么接 |
| --- | --- | --- |
| **插件模块** | 数据走 PBR 业务通道（BLE / 热点 LAN + 会话挑战），功能包是 `.so` | `ConnectionManager` 常规路径 + `ModuleManager` 加载插件页 |
| **设备直连模块** | 模块自己监听一个 HTTPS 服务，客户端是终端 | **本文档**：会话直接 ready，页面与数据通道从 `pages/<目录>/` 装配 |

判断依据写成代码就是 `DeviceDirectPolicy::declared(module_config)`：模块在
`attach` 事件的 `module_config` 里同时给出非空 `business_adapter` 与合法
`https_port`。满足就按设备直连接，不满足就走插件路径。

设备直连形态的存在理由：模块插件跑在 `PrivateNetwork=yes` 的 worker 沙箱里**没有
网络**，`network_request` 也只放行公网、显式拒绝 `192.168/16`。所以「模块自己开
一个局域网 HTTPS 端口」这类设计，天生走不了插件沙箱，必须由宿主进程直连。

---

## 2. 目录结构

```
pages/<目录>/
├── channel.json        # 必填：adapter 名、通道参数、命令映射、data_schema
├── ModulePage.qml      # 必填：页面（也可用 channel.json 的 "page" 改名）
├── components/…        # 可选：页面私有组件，页面里 import "components"
└── <worker>.py         # 可选：设备侧拉数据的脚本（channel.script）
```

安装后位于 `<prefix>/share/orange-pi-terminal/pages/<目录>/`。宿主启动时扫描一遍，
按 `channel.json` 建索引；不在这个目录里的模块不会被装配（但会话仍然会 ready，
只是打不开界面）。

---

## 3. `channel.json`

```json
{
  "schema": "device-page-v1",
  "adapter": "xiaotian_https_v2",
  "title": "红外护栏",
  "icon": "sensors",
  "page": "ModulePage.qml",
  "channel": {
    "program": "python3",
    "script": "worker.py",
    "device_file": "xiaotian-device.json",
    "record_dir": ".local/share/xiaotian/records"
  },
  "data_schema": { "id": "xiaotian.pogo", "data_schema": { "version": 1, "records": { … }, "kv_keys": [] } }
}
```

| 字段 | 必填 | 含义 |
| --- | --- | --- |
| `schema` | 是 | 固定 `device-page-v1`；不认识的版本直接跳过 |
| `adapter` | 是 | 与模块 `module_config.business_adapter` **逐字相等**才装配 |
| `title` / `icon` | 否 | 卡片标题与图标名（`MaterialIcon` 的名字） |
| `page` | 否 | 页面文件名，默认 `ModulePage.qml` |
| `channel.program` | 否 | 拉起 worker 的可执行文件，默认 `python3` |
| `channel.script` | 否 | 目录内的脚本名；空表示纯页面、无数据通道 |
| `channel.device_file` | 否 | 配对文件名，**相对** `AppConfigLocation`（即 `<XDG_CONFIG_HOME>/ModularTerminal/OrangePiTerminal/`） |
| `channel.record_dir` | 否 | 传 `--record-dir` 时用的目录，相对 `$HOME` |
| `data_schema` | 否 | 与插件 manifest 里的 `data_schema` 同构；`appData` 的写入校验靠它 |

`data_schema` 存在的原因是：这类模块没有 manifest，`ConnectionManager::dataSchema()`
只能返回 Missing，而 `ModuleDataApi` 在 schema 无效时会拒绝一切写入，`appAdvice`
也绑不上 `moduleId`——建议链路整条断掉。所以 schema 必须由页面目录声明。

---

## 4. 页面能拿到什么

宿主用 `ModulePageHost::load()` 在**独立引擎**里加载页面，注入项与标准模块页完全
一致，不多不少：

| 注入名 | 内容 |
| --- | --- |
| `sessionModel` | 该实例的会话模型。设备直连模块拿到的是宿主的**设备通道**对象：`data`（模块 status 的原样 map）、`online`、`message`、`hostBatteryPercent`、`hostBatteryValid`，以及 `setEnabled(bool)` / `setRecording(bool)` / `setAuthenticatedUser(key)` |
| `appData` | 按 `moduleId` + 当前用户作用域的数据接口：`query` / `series` / `append` / `appendBatch` / `setValue` / `value` |
| `appAdvice` | 建议通道：`request({record, windowMs})`、`history`、`loadHistory()`；结果走 `adviceReady(requestId, {items, source})` 信号 |
| `userContext` | 只读 `activeUserId` / `locked` / `isAdmin` |
| `hostTheme` | `{background, surface, foreground, accent, scale}` |

页面**不能**直接持有 DB、密钥或宿主服务；写历史一律经 `appData`。导入模块受
`ModulePageHost::allowedImports()` 白名单约束（`QtQuick` / `Layouts` / `Controls`
等纯 UI 模块，相对路径 `import "components"` 允许）。

### 一个容易踩的坑：`adviceReady` 的第二个参数是 map

```qml
function onAdviceReady(requestId, payload) {
    page.adviceItems = (payload && payload.items) ? payload.items : []
}
```

不是数组，是 `{items, source}`。

---

## 5. 模块固件要自报什么

`attach` 事件的 `module_config` 里至少要有：

```json
{
  "schema": "module-transport-v1",
  "business_adapter": "xiaotian_https_v2",
  "https_port": 8443,
  "transport_mode": "device_https",
  "package_transport": "data",
  "module_instance": "xiaotian-<mac>"
}
```

`transport_mode` 写 `device_https` 是显式声明；旧固件写 `fixed_hotspot_lan` 也能被
识别（判据是 `business_adapter` + `https_port` 这组取值自洽）。`module_instance`
必须与配对文件里的 `device_id` 一致，否则通道拿到的 status 会被丢弃。

---

## 6. 宿主侧的装配过程（读一遍就懂，不用改）

1. `attach` 事件进来 → `ConnectionManager::attach()`。
2. `DeviceDirectPolicy::declared(module_config)` 为真 → 不走传输协商，
   `s->direct = true`，状态 `attached → ready`（`SessionStateMachine` 为此加了这条边）。
3. 调 `directModuleProvider(instance, moduleId, module_config)`，由
   `TerminalApplication` 实装：扫 `pages/` 找到 `adapter` 相同的目录，返回
   `{title, icon, pageUrl(本地文件 URL), model(设备通道)}`。
4. 页面 URL 与模型登记进 `PageProvider`，卡片带 `page` 与 `direct: true`。
5. QML 点卡片 → `launch()` 走**通用**模块页路径：`pageProvider.page()` +
   `pageProvider.model()`。宿主界面层没有「这个模块」的分支。
6. 看门狗跳过 `direct` 会话（数据面在模块自己的 HTTPS 上，PBR 只载控制面），
   重复 `attach` 幂等（只刷新触点与 `lastSeen`）。

---

## 7. 加一个模块的检查清单

- [ ] 固件 `module_config` 加上 `business_adapter` / `https_port` / `transport_mode`
- [ ] 新建 `pages/<目录>/channel.json`，`adapter` 与固件逐字一致
- [ ] 写 `ModulePage.qml`，字段名照固件 status 的真实取值，不要猜
- [ ] 需要历史/建议就写 `data_schema`，字段与 `appData.append` 的键一致
- [ ] 需要拉数据就放 `<worker>.py`：从 stdin 读一行一个 JSON 命令，往 stdout 打一行一个 JSON 事件
- [ ] 配对文件放 `AppConfigLocation/<device_file>`（`token` + `pin_sha256` 由 provision 生成）
- [ ] `cmake --install` 后无需重启宿主代码，重启服务即可生效

---

## 8. 现有实例

| 目录 | adapter | 说明 |
| --- | --- | --- |
| `pages/xiaotian/` | `xiaotian_https_v2` | 啸天红外护栏（module_id 0x51），HTTPS 8443 + 证书指纹钉扎 + token |
