# 啸天红外护栏：从「设备直连」迁回「标准插件」

> **历史文档，不代表当前实现。** 当前生产已移除设备直连和预装包，文中“设备直连”“预装包”“Pi 仍 preinstalled”等描述只记录当时状态。当前口径见 [module-package-model.md](module-package-model.md)。

日期：2026-12-01
范围：`modules/xiaotian/`（主机插件 + `esp/` 固件）、`MODULES.md`
状态：**已实施（2026-12-05，`55b249d`；固件在 PR #75 `fa18569f`）**。本文保留为当时的
迁移方案与取舍记录；当前实现与进度看 `docs/xiaotian-migration-progress-2026-12-05.md`。

**2026-12-14 核对后的实际状态**（与下文方案有几处不同）：

- 固件源码在 **`modules/xiaotian/esp/`**（从 PR #75 的 `projects/xiaotian-pogo/firmware/`
  整理进来；旧 `projects/xiaotian-pogo/` 已删除）。
- 固件是**过渡版**：`module_data_service` LAN 4580 已接，但 HTTPS 8443 仍保留为回退。
- 内嵌包与 `package_get` **已实现**（`embedded_package.*` 是真实签名包）；Pi 侧目前仍靠
  `profile.preinstalled=true` 短路，没走下载验签。
- `module_config` 实报 4 个键：`transport_mode`、`package_transport`、`pin_sha256`、
  `module_instance`（`business_adapter` / `https_port` 已删）。
- `module_data_tls` 已合入 `esp/shared/module_data_service`。

---

## 一、为什么要迁

啸天（`module_id = 81`）目前走「设备直连」形态：模块自建 HTTPS 服务，Pi 作为客户端拉数据。
这条路是 `module-devkit/docs/DEVICE-DIRECT.md` 明确提供的正式路径之一，本身没有问题。

但后续计划有变：啸天不只是单条 HTTPS 连接，它要和老的花盆（`module_id = 80`）一样，
走 LinkIt 控制面 + PBR1 + `module_data_service` 业务面的标准插件链路。

这样做的好处：

- 与花盆共用同一套会话状态机、包分发、worker 隔离、页面注入；
- 不再依赖 `ConnectionManager` 里写死的 `xiaotian-device.json` 配对文件名；
- 不再需要「预装包」这一特殊部署路径；
- 拔插语义与其它模块一致，用户心智模型统一。

---

## 二、两条路现在差在哪

| 维度 | 啸天（当前） | 花盆（标准） |
|---|---|---|
| 固件数据面 | 自写 `httpd_ssl` + `POST /v1/rpc` :8443 | `module_data_service`（TLS 版） |
| 数据流向 | **被动**：Pi 发 `{"op":"status"}` 才回 | **主动**：`module_data_service_publish()` 每 2000ms |
| 命令通道 | HTTP body `{"op":"enable","boot_id":…}` | `pi_command_callback` 解 base64 → `{"command":"…"}` |
| 插件取数 | `network_request` 拉 | `pi_module_on_data` 推 |
| 插件动作 | `rpc()` 组 HTTPS 请求 | `send_data()` 下行 |
| 插件包 | **预装**（`findPreinstalledPackage` 扫目录） | **内嵌固件**，走 `package_get/package_chunk` |
| `module_config` | 6 字段，含 `business_adapter` + `https_port` | 3 字段 + `pin_sha256` |
| 会话路径 | `attached → ready`（跳过 12 个中间态） | `attached → connecting → … → ready` |
| 包签名校验 | 不走（可信性来自预装） | Ed25519 逐块验签 |

### 判定只在两个字段

```cpp
// pi_terminal/src/core/DeviceDirectPolicy.h —— 不认 module_id、不认模块名
static bool declared(const QJsonObject &moduleConfig)
{
    const QString adapter = moduleConfig.value(QStringLiteral("business_adapter")).toString();
    if (adapter.isEmpty()) return false;          // ← 去掉 business_adapter 就不再是设备直连
    const int port = moduleConfig.value(QStringLiteral("https_port")).toInt(0);
    if (port <= 0 || port > 65535) return false;
    ...
}
```

所以迁回标准路径**不需要改宿主判定逻辑**，只要固件不再自报这两个字段。

---

## 三、必须先解决的前提：主仓快照落后一个提交

标准插件的 LAN 业务面在 Pi 侧强制 TLS 1.2+ + 证书指纹钉扎：

```cpp
// pi_terminal/src/core/ConnectionManager.cpp:595-603
if (pinned.size() != 32) {
    state(s, "error", "LAN 缺少已登记的证书指纹（pin_sha256）");
    return;   // 不降级明文
}
```

而主仓 `esp/shared/module_data_service/` 是**裸 TCP**，没有 TLS 实现，
也不上报 `pin_sha256`。原因不是「没做」，而是快照钉旧了：

| 事实 | 出处 |
|---|---|
| 主仓固件来源仓库 | `gggitj/ESP-Modular-Terminal-Service` |
| 主仓固定版本 | `16aebdd`（`sdk/README.md:8`） |
| 上游下一个提交 | `5be2927` `feat(data-service): LAN 数据面改用 TLS，指纹随 module_config 上报` |
| 本地 `_esp-old/` 的 HEAD | 正是 `5be2927` |

`16aebdd..5be2927` 之间**只有这一个提交**，涉及 7 个文件：

```
modules/smart-planter/esp/main/main.c                                |   7 +-
modules/smart-planter/esp/sdkconfig.defaults                         |   4 +
esp/shared/module_data_service/CMakeLists.txt               |   2 +-
esp/shared/module_data_service/include/module_data_tls.h    |  35 +++++
esp/shared/module_data_service/include/module_tls_identity.h|  65 +++++++
esp/shared/module_data_service/module_data_service.c        |  30 +++-
esp/shared/module_data_service/module_data_tls.c            | 166 +++++++++++++
```

**这一步是前置依赖**：不把 `5be2927` 合回主仓并同步到 `module-devkit/sdk/esp32/`，
后面所有固件改动都没有 TLS 可用。

同步动作：

```bash
cd Multi-Function-ESP32-Pi-Terminal
# 1) 把 5be2927 的 7 个文件落到 esp/ 对应位置
# 2) 更新 sdk/README.md:8 的固定版本为 5be2927
python3 tools/sync_module_devkit.py --write    # 让 SDK 导出副本跟上
python3 tools/sync_module_devkit.py --check    # 必须 0 差异
ctest -R module_devkit_sync_check
```

---

## 四、迁移方案

### 4.1 固件侧（`modules/xiaotian/esp/`）

**a. 用 `module_data_service` 替换 HTTPS 服务**

```c
// 删掉 node_main.c 里的 httpd_ssl_start(...) 与 /v1/rpc 注册
// 换成：
static const module_data_service_config_t s_data_cfg = {
    .module_id = XT_POGO_MODULE_ID,        // 81
    .module_instance = device_id,           // "xiaotian-<mac>"
    .token = XT_DATA_TOKEN,
    .port = 4580,                           // 对齐花盆
};
module_data_service_set_package_reader(embedded_package_read, NULL);
module_data_service_start(&s_data_cfg, xiaotian_command_cb, NULL);
```

`main/CMakeLists.txt` 的 REQUIRES 增加 `module_data_service`；
TLS 身份用 `5be2927` 引入的 `module_tls_identity.h`，**CN 必须等于 `81`**
（Pi 侧比对完指纹后还要校验 `CN == module_id`）。

**b. 数据从「RPC 响应」改成「主动 publish」**

现有 `node_main.c:101-121` 的 `status()` 返回 20+ 字段。抽成独立 JSON 生成函数，
在采样任务里周期发布：

```c
static void status_task(void *arg)
{
    while (1) {
        char *json = status_json();
        module_data_service_publish((const uint8_t *)json, strlen(json));
        cJSON_free(json);
        vTaskDelay(pdMS_TO_TICKS(2000));   // 与花盆一致
    }
}
```

字段名保持 `xiaotian.node.v2` 现有结构不变，避免插件与 QML 页面整体重写。

**c. 命令走 `pi_command_callback`**

```c
static bool xiaotian_command_cb(const char *event, const char *json, void *ctx)
{
    // 和花盆一致：外层 {"payload":"<base64>"} → 解出 {"command":"enable"}
    if (event && strcmp(event, "data") == 0 && json) {
        /* base64 解码 → cJSON 取 "command" */
        if (!strcmp(cmd, "enable"))            xt_enable(&state, esp_timer_get_time());
        else if (!strcmp(cmd, "disable"))      xt_disable(&state);
        else if (!strcmp(cmd, "record_start")) xt_record_start(&state, owner, session);
        /* … */
    }
    return true;
}
```

`boot_id` / `if_revision` 的乐观并发校验可以保留在固件内部；但插件不再需要
「先读一次 status 拿 revision」——因为 `publish` 已经把这两个字段推给页面了。

**d. `module_config` 去掉两个字段**

```c
// 当时（pogo_service.c）——会命中设备直连；2026-12-05 已删，见下
"\"business_adapter\":\"xiaotian_https_v2\",\"https_port\":8443,"

// 改成——只报 3 个字段 + 指纹
"{\"schema\":\"module-transport-v1\",\"transport_mode\":\"fixed_hotspot_lan\","
"\"package_transport\":\"data\",\"pin_sha256\":\"" MODULE_TLS_PIN_SHA256 "\"}"
```

**已实施**：`modules/xiaotian/esp/main/pogo_service.c` 现在的 `transport_config` 是
`{schema, transport_mode, package_transport, pin_sha256, module_instance}`，
不再有 `business_adapter` / `https_port`。

**e. 内嵌插件包**

标准插件走 `install()` → `package_get/package_chunk`，包必须内嵌进固件：

```cmake
idf_component_register(... EMBED_FILES embedded_package.json embedded_package.tar.zst)
```

用 `module_devkit.py prepare-firmware` 生成这两个文件。**已实现**：固件根目录已有
`embedded_package.json` / `embedded_package.tar.zst`（`xiaotian.ir_fence 2.1.0`，
真实 Ed25519 签名，8 个文件，35,925 B）。

### 4.2 插件侧（`modules/xiaotian/src/module.cpp`）

**a. `on_attach` 简化**

```cpp
// 现在：读 device_host / device_port / pin_sha256 / token 四要素，缺一失败
// 改成：
const auto config = QJsonDocument::fromJson(json).object();
module->instance = config.value("module_instance").toString();
if (module->instance.empty()) return -1;
```

**b. `on_data` 从空实现改成真正解析**

```cpp
// 现在（module.cpp:233）：int pi_module_on_data(...) { return 0; }
int pi_module_on_data(pi_module_handle_t *m, uint8_t, const uint8_t *p, uint32_t n)
{
    const QByteArray json(reinterpret_cast<const char *>(p), int(n));
    m->host->emit_event(m->host->context, "status", json.constData());
    return 0;
}
```

**c. `action` 从 `rpc()` 改成 `send_data()`**

```cpp
const QByteArray cmd = "{\"command\":\"" + QByteArray(name) + "\"}";
m->host->send_data(m->host->context, m->transport,
                   reinterpret_cast<const uint8_t *>(cmd.constData()), uint32_t(cmd.size()));
```

可整段删掉 `rpc()` / `unwrap()` / `base64Decode()`（约 100 行）。

**d. `on_transport_connected` 必须记下 transport**

现在这个函数是空的。`send_data` 需要 `transport` 编号（BLE=1 / LAN=2）。

### 4.3 manifest（`modules/xiaotian/manifest.json`）

```diff
- "data_protocol": "https-json-rpc",
+ "data_protocol": "module-defined-v1",

- "control_protocol": "pbr1",
+ "control_protocol": "pogo-control-v1",

- "network_api": "broker",
+ "network_api": "none",

- "permissions": ["network.broker"],
+ "permissions": ["transport.hotspot_lan"],

- "capabilities": ["network.broker", "device.tls_pin"],
+ "capabilities": ["ir.read", "record.read"],

- "max_payload": 4096,
+ "max_payload": 65532,

- "actions": ["enable", "disable", "sync"],
+ "actions": ["enable", "disable", "record_start", "record_stop"],
```

`network_api: "none"` 是最关键的一行：改完插件物理上没有网络能力，与花盆一致。

### 4.4 宿主侧

**不需要改动。** 固件不再自报 `business_adapter` 后：

```cpp
// DeviceDirectPolicy::declared() → false
// → connectData() → TLS + 指纹比对 + CN==81 → session_open
// → session_ready → install() → package_get 下载 → loadVerified()
// → PageProvider::registerPage → SessionModel（data / lastUpdateMs）
```

`ConnectionManager.cpp:469` 那个硬编码的 `xiaotian-device.json` 读取分支根本不会进入。

### 4.5 部署与信任

| | 现在 | 迁移后 |
|---|---|---|
| 身份来源 | `AppConfigLocation/xiaotian-device.json` | `product.json` 的 `modules["81"]` |
| 指纹 | 配对文件里手填 | 首次 attach 从 `module_config.pin_sha256` TOFU 登记（`TransportPolicy.h:36-48`） |
| token | 配对文件 | `product.json` |
| 插件包 | 预装 `modules/xiaotian-81/` | 固件内嵌，Pi 下载 |
| `cmake` 安装动作 | `install(DIRECTORY package/ ...)` | 仍然安装，但仅作 `stage` 演练用 |

迁移完成后可以删除 `xiaotian-device.json`。

---

## 五、五个待定决策点（需产品确认）

### ① pogo 拔开的语义（已确认：保持「拔开继续」）

原稿写「改成标准插件后，拔开 = detach = 会话结束 = 模块离线」，**与代码不符**。
2026-12-05 核对：

- `pi_terminal/src/core/ConnectionManager.cpp:347-349`：detach 只把 `contact` 置 false，
  状态转 `contact_detached`，注释明确「数据会话继续」；
- 旧独立基线（已移除，原 HANDOVER.md:39）：pogo 拔开不停止 Wi-Fi、不改变 enabled、
  不结束个人会话；验证清单第 3 条也要求「拔开 pogo，监测不中断」；
- 花盆固件带电池与 Wi-Fi，pogo 只是 LinkIt 控制面，拔开不影响 LAN 业务面。

所以标准插件同样支持「拔开继续监测」，**不需要额外心跳**。只有模块断电/掉 Wi-Fi
才会离线。产品决策：保持这条语义。

### ② HTTPS 服务端删不删

`usb_console` 走 UART0，不依赖 HTTPS，所以删掉不影响 USB 调试。
但现场若还有工具在打 `:8443`，需保留。

### ③ `record_*` 租约机制要不要留

固件里有 `session` / `lease 5000ms` / `record_epoch`，做「登录才记录事件」。
而 Pi 侧标准插件路径已经有 `LaneGate` 做用户闸门（`ConnectionManager.cpp:975-995`）。

**两套闸门会重叠。** 建议：固件删租约，只保留 `record_start` / `record_stop` 开关，
用户闸门交给宿主。

### ④ 数据 schema 范围

现在是 `sample.ir_fence` 六字段（`enabled` / `mode` / `changes` / `device_state` /
`wired` / `battery_percent`）。迁到 `publish` 后 status 有 20+ 字段，全存还是只存这六个？

### ⑤ `module_id` 是否保持 81

`MODULES.md` 现在把啸天放在「独立产品（不是模块包）」区。迁成标准插件后，
它应移到「模块」表，形态改为「完整双端」，并更新索引测试。

---

## 六、实施顺序

步子迈小，每步都能单独验证：

| 步 | 动作 | 验证 |
|---|---|---|
| 1 | 把 `5be2927` 合进主仓 + 同步 SDK | `sync_module_devkit.py --check` 0 差异 |
| 2 | 固件加 `module_data_service` + 上报 `pin_sha256`，**暂时保留 HTTPS** | 固件能编译 |
| 3 | **验证底线**：Pi 能 attach 到 81 并走到 `session_ready` | 日志出现 ready |
| 4 | 插件 `on_data` / `action` 改新通道，`network_api` 改 `none` | `module_page_host_test` |
| 5 | 验证业务：数据流、enable/disable、页面刷新 | 真机 |
| 6 | 收尾：删 HTTPS、删 `xiaotian-device.json`、包改内嵌、更新 `MODULES.md` | 全量回归 |

**第 3 步是关键里程碑**：只要 `session_ready` 过了，剩下都是搬运工作。

---

## 七、验收清单

沿用 `module-devkit/docs/PHYSICAL-PI-TEST.md`：

- [ ] `module_devkit.py doctor` 通过
- [ ] host 插件为 `aarch64` ELF
- [ ] `manifest.json`、嵌入 manifest、签名 descriptor 三者一致
- [ ] 固件包来自本次签名包，私钥未进固件工程
- [ ] 控制桥服务 active
- [ ] LinkIt 握手完成
- [ ] 控制桥发出 `attach` 与 `module-transport-v1`
- [ ] 主机插件加载成功，`pi_module_on_attach` 返回成功
- [ ] 业务通道 token 校验通过并有 `session_ready`
- [ ] LAN 模式确认走固定 Pi 热点
- [ ] 执行至少一个 action 并收到真实模块数据
- [ ] 模块主动断开、主机确认、重新连接
- [ ] 停止/卸载无残留线程、回调或旧插件映射

未执行项必须标 `NOT TESTED`，不得标 PASS。

---

## 八、参考

| 主题 | 文件 |
|---|---|
| 移植来源 | `_esp-old/`（`gggitj/ESP-Modular-Terminal-Service` @ `5be2927`） |
| 设备直连设计 | `module-devkit/docs/DEVICE-DIRECT.md`、`docs/DEVICE_PAGES.md` |
| 宿主侧直连实现 | `pi_terminal/src/core/DeviceDirectPolicy.h`、`ConnectionManager.cpp:453-530` |
| 花盆参照实现 | `modules/smart-planter/`、`modules/smart-planter/esp/main/main.c` |
| 验收清单 | `module-devkit/docs/PHYSICAL-PI-TEST.md` |
