# 啸天红外护栏固件（module_id 81 / 0x51）

> 来源：GitHub PR [#75](https://github.com/Axe665/Multi-Function-ESP32-Pi-Terminal/pull/75)
> head `SomaRia-Meta:feat/xiaotian-next` @ `fa18569ff9563b0b4a7bf51ea694b163d8625d16`
> （2026-12-05，已关闭未合并）。按用户要求原样采用远端版本，本机不再维护另一套实现。

## 形态：过渡版（新旧双通道）

| 通道 | 实现 | 状态 |
|---|---|---|
| 控制面 | LinkIt device 角色，`module-transport-v1` 带 `pin_sha256` + `module_instance`，**已去掉** `business_adapter`/`https_port` | 标准模块 |
| 数据面 | `module_data_service` LAN TLS **4580**（`esp/shared` 组件） | 标准模块 |
| 兼容面 | 自建 `esp_https_server`，HTTPS **8443** `/v1/rpc` | 保留为回退 |
| 插件包 | 固件内嵌 `embedded_package.{json,tar.zst}`，宿主 `package_get/package_chunk` 拉取 | 真实 Ed25519 签名 |

## 文件

| 路径 | 作用 |
|---|---|
| `main/node_main.c` | 主逻辑：Wi-Fi、HTTPS 8443、module_data_service 4580、串口 console、每秒 publish |
| `main/pogo_service.c` | 控制面：构造并周期上报 `module-transport-v1`（配置帧后留 80 ms，避免桥板单接收槽覆盖） |
| `main/node_state.c/h` | 红外状态机：20 ms 去抖、变更计数、记录租约、64 条环形事件 |
| `main/main.c` | 遗留探针（GPIO4 心跳），**不在 SRCS 里**，不参与构建 |
| `components/` | 自带 `linkit_sdk`（含 0x51 ↔ XIAOTIAN 映射）、`board_pins`、`diagnostics` |
| `embedded_package.json` / `.tar.zst` | 签名包：`xiaotian.ir_fence 2.1.1`，8 文件（`.so` + manifest + 5 QML），31,654 B |
| `verification/` | 2026-11-18 的 `v21-usb.json` 与 `RESULTS.md`（历史验证记录） |
| `tests/state_test.c` | 状态机单测 |

## 数据面身份

- 首次启动在 NVS（namespace `xiaotian2`，键 `cert81`/`key81`）生成 P-256 自签证书，**CN=81**（宿主校验 `CN == module_id`），私钥不出设备。
- 指纹 `SHA256(证书 DER)` 作为 `pin_sha256` 上报，Pi 侧首次信任登记。
- `module_data_tls_set_identity()` 必须在第一次 accept 之前调用。

## 构建

```bash
export IDF_PATH=~/esp/esp-idf-5.5      # 设备侧用 5.5.4，本机 5.5.0 已验证可编
source "$IDF_PATH/export.sh"
cd modules/xiaotian/esp
idf.py -B build set-target esp32s3
idf.py -B build build
```

组件来源：`EXTRA_COMPONENT_DIRS` 指向仓库根 `esp/shared`（`module_data_service` 等）；自带 `components/` 由 IDF 自动发现。`main/idf_component.yml` 声明 `espressif/mdns ^1.8`。

## 烧录

分区表与旧版一致（`nvs 0x9000`、`phy_init 0xf000`、`factory 0x10000`，app 区 3 MB）：

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  write_flash 0x0 build/bootloader/bootloader.bin \
              0x8000 build/partition_table/partition-table.bin \
              0x10000 build/xiaotian_io4_probe.bin
```

**只写 0x10000** 即可升级，不动 nvs 就不会丢 token/证书。

## 与旧 v2.1.0（已删除的 `projects/xiaotian-pogo`）的差异

| 项 | v2.1.0 | 本版本 |
|---|---|---|
| `module_config` | 带 `business_adapter=xiaotian_https_v2`、`https_port=8443` | 标准四字段 + `pin_sha256` |
| TLS 身份 | 一份 `cert/key`，CN=`xiaotian-<mac>` | 独立的 `cert81/key81`，CN=81 |
| 数据面 | 只有 HTTPS 8443 | HTTPS 8443 + LAN TLS 4580 |
| 插件包 | 无（旧直连的预装包，已废弃） | 内嵌签名包 + `package_get` |
| 主循环 | 每秒打印 status | 每秒打印 + 每秒 publish 精简 status（删 11 键，保留 `boot_id`/`revision`） |

## 真机验证（2026-12-15）

- ESP32-S3（MAC `d8:85:ac:dd:b3:b8`）只写 `0x10000` 烧录 app，NVS 保留；启动日志为 `NODE_READY version 2.1.2`。宿主确认 `固件 2.1.2`。
- 2.1.1 签名包在 Pi 内用现有发布私钥签名，公钥验签通过；宿主通过 `package_get` 接收并安装到 `/usr/lib/orange-pi-terminal/modules/961c8ce9…`。
- 页面自动采样已入库（`module data append ok record=sample.ir_fence`），2.1.1 QML 的 `adviceSource` 读取 `payload.source`，不再读不存在的 `currentAdvice.source`。
- 2.1.2 修复数据通道动作响应回完整 status 超过 512 字节的问题；启用/刷新后不再出现 `INVALID_MESSAGE`。
- 云端建议当前为 `L1OUT_FALLBACK`（`source=rule`），来源标签显示端侧规则/本地模型；云端主机 `192.168.31.184` 未响应时无法验证“云端模型”标签。
- HTTPS 8443 分支在固件中保留作历史回退，但宿主生产已不支持设备直连；正常路径只走标准 LAN 4580。
- `embedded_package.*` 用的是平台发布私钥签的名；若 Pi 的 `public_key` 已更换，需重签。
