# 啸天固件 2.1.2 构建验证记录（2026-12-16，历史）

> **历史版本记录**：本次构建使用 `xiaotian.ir_fence` **2.1.2**。当前仓库跟踪包版本为 **2.1.3**（建议入口修复后重签），
> 2.1.3 的构建/验签/烧录结果需另行记录；本文件不构成 2.1.3 的验证结论，也不把编译通过当成硬件验收。

范围：`modules/xiaotian/esp` 四模式改造（LinkIt 传输字段、BLE-only 配对入口与热点包 HTTP、
旧独立主机链路清理）。本轮**只完成四种模式的编译验证**；真机烧录、pogo 握手、真实 LAN/BLE 会话、
配对与热点包联调由维护者统一安排现场实测，本文件不把编译通过当成硬件验收。

## 构建方式

在仓库根目录、已 `source ~/esp/esp-idf-5.5/export.sh` 的环境下，用当前 `build_scripts/build_module_variant.sh`
（已支持四模式）构建；构建目录放在仓库外的本地私有目录，不提交。

```bash
export PI_MODULE_SDKCONFIG=<仅含 CONFIG_IDF_TARGET="esp32s3" 的临时 sdkconfig，未提交>
export PI_MODULE_PACKAGE_DIR="$PWD/modules/xiaotian/esp"
bash build_scripts/build_module_variant.sh xiaotian LAN            <本地构建目录>/lan
bash build_scripts/build_module_variant.sh xiaotian BLE            <本地构建目录>/ble
bash build_scripts/build_module_variant.sh xiaotian DUAL_BLE_FIRST <本地构建目录>/dual_ble_first
bash build_scripts/build_module_variant.sh xiaotian DUAL_LAN_FIRST <本地构建目录>/dual_lan_first
```

- 啸天的 token 与 Wi-Fi 凭据在设备 NVS 中生成/配置，不来自 sdkconfig；临时起点 sdkconfig 无需任何凭据，
  其余配置由 `sdkconfig.defaults` 填充。脚本按模式写入 `CONFIG_APP_PI_TRANSPORT_*`、`CONFIG_APP_PI_PACKAGE_*`
  与 `CONFIG_BT_ENABLED`/`CONFIG_BT_NIMBLE_ENABLED`。
- 构建使用的内嵌签名包是当时仓库跟踪的 `embedded_package.json` / `embedded_package.tar.zst`
  （`xiaotian.ir_fence` 2.1.2，32,036 B）。
- 四次构建日志中 `warning:` / `error:` 检索无输出（第三方与 ESP-IDF 组件亦未出现）。

## 结果

| MODE | `transport_mode` | `package_transport` | 生成的 BT 配置 | 结果 | `xiaotian_io4_probe.bin` |
|---|---|---|---|---|---|
| `LAN` | `fixed_hotspot_lan` | `data` | `CONFIG_BT_ENABLED` 关闭 | 通过 | 1,026,320 B |
| `BLE` | `fixed_ble` | `hotspot_lan` | `CONFIG_BT_ENABLED=y`、`CONFIG_BT_NIMBLE_ENABLED=y`、`CONFIG_BT_NIMBLE_NVS_PERSIST=y`、`CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y` | 通过 | 1,211,744 B |
| `DUAL_BLE_FIRST` | `dual_ble_first` | `data` | 同上（BT + NimBLE 持久化） | 通过 | 1,217,600 B |
| `DUAL_LAN_FIRST` | `dual_lan_first` | `data` | 同上（BT + NimBLE 持久化） | 通过 | 1,217,600 B |

四个模式均生成 `bootloader/bootloader.bin`（21,088 B）与 `partition_table/partition-table.bin`（3,072 B）；
app 分区为 3 MB，四份镜像均有充足余量。各构建目录的 `sdkconfig.private` 保留了对应模式的
`CONFIG_APP_PI_TRANSPORT_*`、`CONFIG_APP_PI_PACKAGE_*` 与 `CONFIG_BT_ENABLED` 取值。

另测默认配置：在干净的 sdkconfig 下不传模式脚本直接 `idf.py -B <目录> -DSDKCONFIG=<干净路径> build`，
生成 `CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN=y`、`# CONFIG_BT_ENABLED is not set`，app 同为 1,026,320 B；
说明默认 `sdkconfig.defaults` 即 LAN-only，BLE 选项只在 NimBLE 启用时生效。

## 符号检查

- LAN-only ELF 中检索 `nimble|ble_gap|ble_gatts|module_data_ble`：**0 条**；未编译 NimBLE/BLE GATT 源码。
- BLE-only ELF 存在 `module_data_service_start_pairing`、`module_data_service_start_ble_only`、
  `module_data_service_start_package_http`、`module_data_service_ble_key_ready`，字符串含 `fixed_ble`、
  `hotspot_lan`、`XIAOTIAN_IR_81`、`module-transport-v1`。
- LAN-only ELF 字符串含 `fixed_hotspot_lan`、`module-transport-v1`，不含 BLE GAP 名。

## 尚未在本轮验证

- 真机烧录与启动日志（`NODE_READY`、`WIFI_READY`、`XT_LEGACY` 旧身份擦除日志）。
- pogo 与桥板真实握手、配置帧字段在桥板/宿主侧的解析结果。
- LAN-only / 双模的真实 LAN 会话与 mDNS 重播、BLE-only 的配对入口与 BLE 会话、热点包 HTTP 的
  允许网关校验与下载验签。
- 宿主侧四模式策略、访问门控与插件页面联调。

## 历史记录说明

此前版本的串口抓包记录包含已删除的独立主机链路字段，已不适用于当前标准链路并从本目录移除；
仍有效的硬件接线、pogo 身份与现场验收要点保留在 [README.md](../README.md) 与
[UPSTREAM-HANDOVER.md](../UPSTREAM-HANDOVER.md)。
