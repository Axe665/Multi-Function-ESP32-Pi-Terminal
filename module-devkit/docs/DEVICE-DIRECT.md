# 设备直连模块（自带 HTTPS 数据面）

> **已过时，仅供历史参考。** 当前终端生产实现不支持设备直连；`module_device_https` 组件及其 SDK 副本、宿主 `HttpDeviceClient` 和旧控制器均已删除，本文中的代码和宿主接口不再存在。新模块只使用标准签名包，参考 `modules/smart-planter` 与 `modules/xiaotian`。当前口径见 [module-package-model.md](../../docs/module-package-model.md)。

适用于「模块自己开一个局域网 HTTPS 服务，Pi 作为客户端拉数据」的形态。
红外护栏（module_id 0x51）就是按这条路径接进来的。

## 和标准插件模块的区别

| | 标准插件模块 | 设备直连模块 |
| --- | --- | --- |
| 数据面 | PBR 的 BLE/LAN 业务通道（帧协议 + 挑战应答） | 模块自建 HTTPS，Pi 拉取 |
| 模块固件用哪个组件 | `module_data_service` | **`module_device_https`** |
| Pi 侧会话 | attached→connecting→…→ready | attached→ready（不建业务通道） |
| 页面与数据 | 插件包（manifest + .so + qml） | **同一套插件包** |
| 插件怎么拿数据 | `pi_module_on_data`（宿主推） | `network_request` 代发（宿主白名单） |

**为什么单独一个组件**：这条路的差别是**数据流方向**，不是“主数据面不安全”——
`module_data_service` 的 LAN 面已经是 TLS 1.2+ 服务端（`module_data_tls.c`）+
自签证书指纹钉扎 + token，能对接当前 Pi。两者的真正区别是：

- `module_data_service`：**模块起服务、Pi 来连**，宿主主动推/收（`pi_module_on_data`）；
- `module_device_https`：**模块起 HTTPS、Pi 来拉**，插件用 `network_request` 代发，
  适合设备自己就能联网、不依赖 Pi 开热点的场景。

所以选型看网络拓扑，不要理解成“后者才有加密”。BLE 面另说：宿主强制
`0xB1‖challenge` HMAC 应答，固件侧尚未实现，两种组件都走不通 BLE。

## 模块固件

```c
#include "module_device_https.h"

static void *status_json(void *ctx) {
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "enabled", state.enabled);
    cJSON_AddStringToObject(j, "mode", state.enabled ? "monitoring" : "standby");
    return j;                       // 组件会合并进 status 响应
}
static void *command_json(void *ctx, const char *op, const void *request) {
    if (strcmp(op, "enable") == 0) { /* 校验 boot_id/if_revision 后置位 */ }
    if (strcmp(op, "disable") == 0) { /* ... */ }
    return NULL;                    // NULL → 组件回 {"ok":false,"error":"unknown_op"}
}

module_device_https_config_t cfg = {
    .module_id = 0x51,
    .module_instance = "mymodule-<mac>",
    .app_name = "my_module",
    .version = "1.0.0",
    .port = 8443,
    .status_json = status_json,
    .command_json = command_json,
};
ESP_ERROR_CHECK(module_device_https_start(&cfg));
```

attach 时在 `module_config` 里自报：

```json
{"schema":"module-transport-v1",
 "business_adapter":"device_https_v1",
 "https_port":8443,
 "package_transport":"data",
 "module_instance":"mymodule-<mac>"}
```

组件提供的 RPC：`status`、`provision`（返回 token 与证书指纹）、`set_wifi`
（需注册回调），其余 op 交给 `command_json`。请求必须带
`Authorization: Bearer <token>`。

## Pi 侧插件包

页面走标准插件包（`modules/<id>/`），数据用 `network_request`：

```c
const char *reply = host->network_request(host->context,
    "{\"method\":\"POST\",\"url\":\"https://192.168.31.166:8443/v1/rpc\","
    "\"headers\":{\"Authorization\":\"Bearer <token>\"},"
    "\"bodyBase64\":\"...\",\"timeoutMs\":5000}");
```

三条约束，踩了会安静地失败：

1. **不要在自建线程里调 `network_request`**。它是宿主的同步 IPC，内部有
   QSocketNotifier；跨线程调用会打 `Socket notifiers cannot be enabled or
   disabled from another thread`，请求根本发不出去。轮询节奏交给宿主的
   `pi_module_action("sync")`，插件在里面同步做一次即可。
2. **地址白名单由宿主登记**，来源是配对文件的 `host` + `pin_sha256`；插件自己
   无法扩白名单，也无法指定别的目标。
3. **证书是自签的**：宿主对白名单目标先 `VerifyNone` 再比对指纹，指纹不符就
   abort（请求体一个字节都不发）。所以 `pin_sha256` 必须真的写进配对文件。

## 配对

首次现场配对时 Pi 调 `provision`，把 `{device_id, token, pin_sha256, port}`
写进 `AppConfigLocation/<device_file>`。之后 Pi 用这四个要素连设备；配对文件
丢了模块就离线，不会退回明文。
