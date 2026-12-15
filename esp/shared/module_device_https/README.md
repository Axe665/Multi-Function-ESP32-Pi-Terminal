# module_device_https：设备直连数据面

> **过时组件，仅历史保留。** 宿主的设备直连路径已移除，本组件不再被当前花盆或啸天模块使用。不要在新模块中引用。清单与原因见仓库根目录 `docs/legacy-module-paths.md`。

模块自己起一个 HTTPS 服务（自签 ECDSA P-256 证书 + 32 字节 token），Pi 端作为
客户端拉数据。**这是「设备直连模块」形态的标准实现**，和 `module_data_service`
（裸 TCP，无 TLS/HMAC）不是同一条路——后者在要求 TLS + 指纹钉扎的 Pi 上会在
`session_ready` 之前被拒（见 `module-devkit/README.md` 的「能力边界」）。

## 模块侧要做的三件事

1. WiFi 拿到地址后调 `module_device_https_start()`，填 `status_json` 与
   `command_json` 两个回调；
2. 在 PBR attach 的 `module_config` 里自报：
   ```json
   {"schema":"module-transport-v1",
    "business_adapter":"device_https_v1",
    "https_port":8443,
    "package_transport":"data",
    "module_instance":"<你的实例名>"}
   ```
3. 把 `module_device_https_fingerprint()` 与 `module_device_https_token()`
   交给 Pi 完成配对（现场首次由 Pi 调 `provision` 取走，之后写进配对文件）。

## Pi 侧对应什么

- `DeviceDirectPolicy` 看到 `business_adapter` + `https_port` 就把会话置为
  `attached → ready`，不建 BLE/LAN 业务通道；
- 页面与数据由标准插件包提供（`modules/<id>/`：manifest + .so + qml），插件用
  宿主的 `network_request` 代发请求（worker 沙箱没有网络）；
- 宿主只对**配对文件里那台设备**放行（精确 host:port + 证书指纹），命中后
  直连、不经本地代理。

## 为什么不用 module_data_service

`module_data_service` 的 LAN 数据面是 `socket/bind/listen` 裸 TCP，BLE 面也没有
Pi 要求的 `0xB1‖challenge` HMAC 应答。用它编出来的固件在当前 Pi 上通不了，
而补 TLS/HMAC 把它改到能通，工作量与「另起一个明确的 HTTPS 组件」相当，
且会让原本给裸 TCP 用的模块无法回退。所以这里单独立一个组件，语义清楚：
**要安全数据面就用它，其余保持原样。**
