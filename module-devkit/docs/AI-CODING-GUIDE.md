# AI 模块开发引导组件

> **当前模块实现口径**：`template/` 生成的模板固件已改用 `module_transport_runtime`（四种传输模式）与 `module_data_service`，不再使用过时的 `module_control_service`。设备直连和宿主预装包已从生产实现移除；开发机无 Pi 时用 `module_devkit.py quickstart` 走完离线流程（详见 [README](../README.md)、[文档总索引](../../docs/README.md) 与根 `AGENTS.md`）。当前规则见 `docs/module-package-model.md`，传输路线（四种 `transport_mode` 与 BLE/LAN 契约）见 [module-ble-transport.md](../../docs/design/module-ble-transport.md)，公共运行时实现见 [generic-module-runtime.md](../../docs/design/generic-module-runtime.md)。

本文件是给 AI coding 工具的操作契约。把整个 `module-devkit/` 目录提供给 AI，先读根 `AGENTS.md`（以及 `init` 在模块工程里生成的模块级 `AGENTS.md`），再阅读本文件，然后修改模块工程。

本文命令从主仓库根目录举例；独立SDK使用者去掉命令中的 `module-devkit/` 前缀即可。`sdk/`、`template/` 等路径相对SDK根目录；示例模块在主仓库 `modules/`。

## AI 的目标

已有环境模块硬件时，优先阅读 `modules/smart-planter/README.md` 和 `VALIDATION.md`，复用真实日/周历史、电量、图示和原生测试。用 `module_devkit.py stage PROJECT BUILD PACKAGE --arch aarch64` 收集完整资源；不得只打包入口QML而漏掉同目录组件。

引导开发者从零完成一个双端模块（无 Pi 时先用 `quickstart` 跑通离线流程）：

1. 明确模块功能、硬件、模块 ID、传输模式和数据格式；
2. 生成主机插件、QML 页面和 manifest（`init` 或直接 `quickstart`）；
3. 生成 ESP32-S3 固件业务逻辑（模板已接入 `module_transport_runtime` 的四模式框架）；
4. 使用 `module_data_service` 与 `module_transport_runtime`；不要使用已过时的 `module_control_service`；
5. 构建主机插件（`build`，生产用 `--arch aarch64`）与对应传输模式的固件（`LAN` / `BLE` / `DUAL_BLE_FIRST` / `DUAL_LAN_FIRST`）；
6. 用 `package-sign`（开发密钥或生产私钥）生成可信包，并用 `verify` 本地离线验签；运行 `mock` 做本地联调；
7. 开发机没有 Pi 时可完整走 `quickstart`：init → validate/schema → test → build → package-sign → verify → mock → firmware（开发密钥/开发 token/开发 sdkconfig 自动生成在本机 `.devkit/`，不入库）；
8. 生成物理 Pi 验收清单并指导逐项测试（本地 mock 不能代替真机验收）。

## 不可违反的规则

- 不读取、打印、提交或复制私钥、token、Wi-Fi 密码和私有 sdkconfig。
- 不生成新的公钥替换目标 Pi 的信任链。本地开发密钥只在 `.devkit/`，签出的开发包不能直接装生产 Pi，除非生产 Pi 显式配置该开发公钥；生产交付必须用生产私钥重签。
- 本地 mock 的边界：LAN 只覆盖 TLS 1.2+ 指纹固定 + `session_open`/`package_get`/`data` 回环闭环；BLE/双模的本地 mock 只覆盖构建、签名、包验证与协议帧层（双模额外覆盖 LAN lane），真实 BlueZ/GATT/SMP 配对与 `0xB1` 挑战应答必须真机验收，不能把 mock 结果写成 BLE 通过。
- 不把 `send_control` 当业务数据通道。**方向别写反**：上行（模块 → 宿主）用
  `emit_event` / `publish_event`，固件侧是 `module_data_service_publish`；
  下行（宿主 → 模块）才是 `send_data`，模块在 `pi_module_on_data` 里收。
- 传输模式按 `module-transport-v1` 的 `transport_mode` 分四种：`fixed_hotspot_lan`、`fixed_ble`、
  `dual_ble_first`、`dual_lan_first`。只有双模按优先级对链路故障回退；每次切换重新认证，
  token、证书/身份、挑战响应、密钥缺失等安全失败不回退。
- 不同传输模式使用独立 build 目录。
- 不把编译成功说成物理验收成功。
- 不烧录、不重启 Pi 服务，除非开发者明确确认目标设备和操作。
- `pi_module_stop()` 必须停止线程、定时器、回调和异步发送。

## 宿主能提供什么（v3 能力清单）

这一节是「当前项目领先于旧文档/旧 SDK 的部分」。照着老仓库写的模块会漏掉它们，
表现为：页面拿不到数据、请求被静默拒绝、或者干脆没意识到这些能力存在。

### QML 侧：模块页拿到的上下文属性

宿主 `ModulePageHost` 每次加载都新建 context，注入下面这些对象。**按名字直接用**，
不需要 import、不需要 require：

| 名字 | 提供什么 |
| --- | --- |
| `appData` | 模块数据入口（v3 名称）。`moduleId`、`ready`、`schemaReady`、`lastError`；`records()`、`append(record, fields)`、`appendBatch`、`query(record, {from,to,limit})`、`series(record, field, {spanMs, stepMs})`、`validateRecord`、`requestAdvice()` |
| `moduleData` | 同上，**兼容别名**，保留一个版本周期。新代码写 `appData` |
| `appAdvice` | 建议通道。见下 |
| `appNetwork` | 异步 HTTP(S)。`request({method,url,headers,bodyBase64,timeoutMs})` 返回 id，结果走 `finished(id, response)` 信号；`allowed`、`lastError` |
| `appFiles` | 受控文件。`request(op, args)`，op 取 `read/write/mkdir/rename/remove`；`appRoot`、`allowed`、`writeGrantExpiresAt`、`requestWriteAccess()` |
| `sessionModel` | 当前会话 |
| `userContext` | 当前用户信息 |
| `hostTheme` | 宿主主题令牌 |

两个容易踩的点：

- **别用 `data` 当属性名**。`QQuickItem` 自带 `data`（子项列表），会遮蔽同名 context property，
  页面调到的永远是子项列表。宿主因此用 `moduleData` / `appData`。
- **`appFiles` 的写权限是申请的，不是默认给的**：`requestWriteAccess()` 之后等
  `writeGrantExpiresAt` 变化，写类操作才会通过。

### 落库：页面必须自己写，宿主不会替你写

这是新模块最容易漏、且**不会报任何错**的一步。

- 固件侧 `emit_event` / `pi_module_sdk::publish` 发出去的是「上行一条记录」；
- 宿主收到 `sample` 事件后只做两件事：更新 `sessionModel.data`（给页面显示）、
  写一条老的单值历史；**不写 `module_records`**；
- 真正入库的是模块页里的 `appData.append(record, fields)`。

不做这一步的后果是连锁的：`appData.query()` 永远返回空 → 页面曲线空 →
规则引擎的 5 分钟窗口没数据 → `appAdvice` 只会回 `NO_ADVICE` → 端→边遥测也没得发。

推荐写法（模板已经内置）：

```qml
readonly property var incoming: sessionModel ? sessionModel.data : ({})

function appendSample(silent) {
    if (!page.dataReady) return false
    const d = page.incoming || ({})
    const fields = ({})
    for (let i = 0; i < page.metrics.length; ++i) {
        const key = page.metrics[i].key
        const v = d[key]
        if (v === undefined || v === null) continue
        fields[key] = (typeof v === "boolean") ? v : Number(v)
    }
    if (Object.keys(fields).length === 0) return false
    return !!(appData.append(page.sampleRecord, fields) || {}).ok
}

Timer {   // 30 s 一帧：5 分钟窗口开满 90 s 就够 3 条，满足规则默认 min_samples
    interval: 30000; repeat: true; running: page.visible && page.dataReady
    onTriggered: page.appendSample(true)
}
```

两个容易踩的细节：
- **字段名可能和固件发的不一样**。固件常用 `temperature_C`（历史命名），
  manifest 的 `data_schema` 要全小写 `temperature_c`；这一步映射要在页面里显式做，
  别指望自动对上。
- **`recorded_at` 缺省用宿主接收时间**，一般不用填；只在回放历史数据时才自己给，
  且必须落在 `[now-365d, now+5min]`，越界会被拒。

### 固件侧的三条硬限制

这三条都不在 manifest 里、也不会被 `validate` 检查出来，踩了才知道：

1. **单条业务上行 ≤ 512 字节**。宿主 `LaneGate` 对每条业务消息限制 512B，
   超出整条丢弃并置 `INVALID_MESSAGE`；而固件侧 `module_data_service_publish`
   只限 65532，不会提前拦住你。字段多的模块要自己裁（啸天就是这么裁掉 `pin_hex` 的）。
2. **`CONFIG_ESP_MAIN_TASK_STACK_SIZE` 至少 8192，在 `app_main` 里跑 mbedtls
   生成证书要 16384**。ESP-IDF 5.5 默认只有 3584，照抄“运行期生成 TLS 身份”
   那段示例而不改栈，表现为启动即 `A stack overflow in task main`。
3. **业务数据要登录用户后才放行**。宿主侧 `LaneGate::requestSwitch` 在未登录/
   未绑定用户时直接拒绝（只记 warning，模块侧完全无感）。联调顺序必须是
   **先登录终端 → 再插模块/开模块页**，否则看到的是“数据发出去了但页面永远空”。

### 数据胶囊 `summary`：不写，助手页只显示「已连接」

manifest 的 `data_schema.records.<record>` 里可以声明 `summary`（1–3 个胶囊），
助手页「已连接模块」那一行就靠它显示温湿度这类摘要：

```json
"summary": [
  {"fields": ["temperature_c"], "format": "{temperature_c} ℃"},
  {"fields": ["temperature_c", "humidity_rh"]}
]
```

- `format` 用 `{字段名}` 占位；不写 `format` 就自动拼成「值 单位 · 值 单位」；
- `stale_after`（秒，默认 600）控制胶囊多久变灰并补上采集时间；
- **不写 `summary` 的模块不会报错**，只是助手页那一行永远只有状态词
  （`已连接` / `暂无数据`），用户看不出这个模块在测什么。

### 建议通道 `appAdvice`

```qml
Component.onCompleted: {
    appAdvice.setModuleId(appData.moduleId)
    appAdvice.request({ record: "measurement.env", windowMs: 300000 })
}
Connections {
    target: appAdvice
    function onAdviceReady(requestId, payload) { /* 展示 payload */ }
    function onAdviceFailed(requestId, reason) { /* 展示失败原因 */ }
}
```

- `windowMs` 只接受 `300000` / `3600000` / `86400000` 三档；
- `record` 必须是 manifest `data_schema` 里声明过的记录名；
- 建议是**异步**返回的：必须接 `adviceReady` / `adviceFailed`，只发 `request` 不收结果
  会让页面永远停在 loading；
- `status` / `lastError` 反映通道状态（`unavailable` / `refreshing` / `ready`）。
  云端不可用时它仍会尝试边/端本地方案，模块页要如实显示 `lastError` 而不是假装成功。

### C++ 侧：`pi_host_services` 的九个回调

九个字段都在 `pi_module_api.h` 里，但**两种运行模式的能力不同**，不要按“全都能用”写代码：

| 能力 | worker 模式（默认） | inproc 模式（`ORANGE_PI_MODULE_INPROCESS=1`） |
| --- | --- | --- |
| `send_data` / `emit_event` / `publish_event` | ✅ | ✅ |
| `send_control` | ❌ 直接返回 -1（`module_worker_main.cpp:124`，明确拒绝而不是假装成功） | ✅ |
| `publish_action` | ❌ 空实现（`:250`） | ✅ |
| `network_request` / `file_request` / `data_directory` / `log` | ✅ | ✅ |

**老宿主的函数指针可能是空的**——调用前判空（`pi_module_sdk` 的封装已经替你做）。
依赖 `send_control` 或 `publish_action` 的模块，在默认部署下拿不到效果。

| 回调 | 用途 |
| --- | --- |
| `send_data` | 下行 JSON 到设备（业务通道） |
| `send_control` | PBR1 桥控制面，**只用于桥板诊断**，不是业务通道 |
| `emit_event` | 上行业务记录（v3 推荐，带 context） |
| `publish_event` | 同上，老签名，`emit_event` 为空时回退 |
| `publish_action` | 上报 UI 动作文本 |
| `data_directory` | 模块自己的可写数据目录 |
| `log` | 写 worker 日志 |
| `network_request` | **同步** HTTP(S)，最长 35 s，仅公网 |
| `file_request` | **同步**受控文件操作，写限本模块 app root |

`pi_module_sdk.h` 里对应封装：`send_json`、`send_control`、`publish`、`data_directory`、
`network_request`、`file_request`、`log`，以及 `has_network` / `has_file` /
`has_data_directory` 三个能力探测。

两处必须记住的语义差：

- **C++ `network_request` 同步、QML `appNetwork.request` 异步**。C++ 侧不要在
  `on_data` 热路径里调它，会卡住整个 worker 最长 35 秒。
- **两者的返回值/响应只在下一次调用前有效**（宿主复用缓冲区）；`pi_module_sdk`
  已经拷成 `std::string`，直接用裸 `host->network_request(...)` 时自己拷。

网络与文件都不是自动可用的：要宿主在 manifest 里授予 `network_api` / `file_api`
对应权限，未授权时一律返回 `{"ok":false,...}`（默认拒绝）。

## AI 工作流程

### 阶段 0：需求确认

必须向开发者确认：

- 模块名称和 `module_id`（1–255）；
- ESP32-S3 板型和 GPIO/I2C/SPI 引脚；
- 传输模式：`LAN` / `BLE` / `DUAL_BLE_FIRST` / `DUAL_LAN_FIRST`（对应 manifest 与固件的四种 `transport_mode`）；
- 传感器/执行器功能；
- 命令和数据 JSON/二进制格式；
- 页面需要显示和控制的内容；
- 是否已有平台签名私钥路径（只确认路径，不读取内容）。

没有这些信息时，不要猜硬件引脚或协议字段；先生成待确认清单。

### 阶段 1：初始化

```sh
python3 module-devkit/module_devkit.py quickstart ./my-module \
  --module-id <ID> --name "<模块名>" --transport LAN --non-interactive
# 或只初始化后按步骤做：
python3 module-devkit/module_devkit.py init ./my-module \
  --module-id <ID> --name "<模块名>"
```

检查生成的：

- `manifest.json`（v3：`platform_api=2`、`min_host_api=3`、`data_schema`）
- `module.cpp`
- `qml/ModulePage.qml`
- `firmware/main/main.c`（`module_transport_runtime` 四模式框架与演示发布）
- `firmware/main/Kconfig.projbuild`（`APP_PI_TRANSPORT_*` / `APP_PI_PACKAGE_*`）
- `AGENTS.md` 与 `README.md`（模块级开发约束）

### 阶段 2：实现业务

AI 只修改模块工程，不修改 SDK 内置协议组件。实现顺序：

1. ESP32 硬件初始化和驱动；
2. 命令回调和参数校验；
3. 传感器采样/执行器控制；
4. `module_data_service_publish()` 发布数据；
5. 主机 `pi_module_on_data()` 解析数据；
6. `pi_module_action()` 发送命令；
7. QML 页面状态、错误和加载显示。

### 阶段 3：脱机检查与本地签名/验签

```sh
python3 module-devkit/module_devkit.py doctor
python3 module-devkit/module_devkit.py validate ./my-module
python3 module-devkit/module_devkit.py schema check ./my-module
python3 module-devkit/module_devkit.py test ./my-module
python3 module-devkit/module_devkit.py build ./my-module --arch native
python3 module-devkit/module_devkit.py package-sign ./my-module --arch native
python3 module-devkit/module_devkit.py verify ./my-module/dist/package \
  --key ./my-module/.devkit/keys/public.pem --module-id <ID>
```

`package-sign` 默认在 `<project>/.devkit/keys/` 自动生成本地开发密钥；开发密钥只在本机，不入库，开发包不能直接装生产 Pi。也可用 `--key` 指定生产私钥；`--arch aarch64` 走 ARM64 交叉编译，本机没有 aarch64 Qt SDK 时默认 `--arch native` 只做离线验证。

若拥有匹配平台私钥且要发布生产包，可用 `release`（默认 native；生产必须 `--arch aarch64`）：

```sh
python3 module-devkit/module_devkit.py release ./my-module ./release \
  /secure/platform-private.pem \
  --arch aarch64 \
  --toolchain /secure/pi-toolchain.cmake \
  --firmware-mode LAN \
  --sdkconfig /secure/sdkconfig
```

`--firmware-mode` 支持 `LAN` / `BLE` / `DUAL_BLE_FIRST` / `DUAL_LAN_FIRST`（与 `firmware-build.sh` 的四模式映射一致）。AI 必须检查输出中的 `.so` 为 `aarch64`，并验证 `package.json` 使用目标 Pi 公钥通过验签。不能把开发密钥包称为生产可信包。

### 阶段 4：本地 mock 联调

```sh
# LAN：真实 TLS 1.2+ 指纹固定 + session_open/package_get/data 回环闭环
python3 module-devkit/module_devkit.py mock ./my-module/dist/package \
  --key ./my-module/.devkit/keys/public.pem \
  --module-id <ID> --arch native --transport LAN

# BLE / 双模：签名/包验证 + module-transport-v1 协议帧层主机自检；
# 双模额外跑 LAN lane 闭环，但 BLE lane 不做本地模拟。
python3 module-devkit/module_devkit.py mock ./my-module/dist/package \
  --key ./my-module/.devkit/keys/public.pem \
  --module-id <ID> --arch native --transport BLE
```

也可用 `mock-device.py <package-dir> --tls` 手工起带 TLS 的回环设备；`mock-device.py <package-dir> --tls --self-check --public-key <pem> --module-id <ID> --arch native` 可跑完闭环后退出。

AI 应测试 action、数据解析、异常数据、断开和重连逻辑。模拟测试不代表真实 BLE/BlueZ/GATT、Wi-Fi、LinkIt 或传感器通过；BLE/双模真实链路必须上真机。

### 阶段 5：实机验收

AI 必须打开 `PHYSICAL-PI-TEST.md`，逐项询问开发者并记录：

- 控制桥 attach；
- `module-transport-v1`；
- 模块声明的传输模式（LAN、BLE 或双模）与实际业务通道一致；
- token/session_ready；
- 真实命令和数据；
- 断开/重连；
- QML 页面；
- 固件和包 SHA256。

任何未执行项目必须标记为 `NOT TESTED`，不得标记 PASS。

## AI 每轮输出格式

```text
当前阶段：需求 / 初始化 / 主机 / 固件 / 构建 / 签名 / 模拟 / 实机
已完成：
当前要做：
需要开发者确认：
执行命令：
预期结果：
风险或未测试项：
下一步：
```
