# 啸天红外护栏模块固件（module_id 81 / 0x51）

标准模块形态：LinkIt 控制面 + `module_data_service` LAN TLS 数据面 + 内嵌签名插件包。

## 形态判据（别和旧工程搞混）

| 对象 | 位置 | 说明 |
|---|---|---|
| **本工程（现场形态）** | `modules/xiaotian/firmware/` | `project(xiaotian_ir_fence)`，组件来自 `module-devkit/sdk/esp32/components`，走 `module_data_service` LAN 4580 |
| 旧设备直连工程 | `projects/xiaotian-pogo/firmware/` | v2.1.0，自己 `httpd_ssl` 起 HTTPS 8443、`module_config` 带 `business_adapter`/`https_port`；**已删二进制，只留源码作参考** |
| 旧固件备份 | `firmware-backups/xiaotian-2.1.0-2026-11-18/` | 2026-11-18 构建的 v2.1.0 可烧镜像 + `SHA256SUMS`，用于回滚或对照 |

## 与 v2.1.0 的差异（只有通道，业务逻辑不变）

| 项 | v2.1.0 | 本工程 |
|---|---|---|
| 数据面 | 自建 `esp_https_server`，HTTPS 8443 `/v1/rpc` | `module_data_service`，LAN TLS 4580，`session_open` + `publish`/命令 |
| 控制面 `module_config` | 带 `business_adapter=xiaotian_https_v2`、`https_port=8443` | 标准 4 字段 + `pin_sha256`（桥板只透传、不强制取值） |
| TLS 证书 CN | `CN=xiaotian-<mac>` | **`CN=81`**（宿主 `HotspotLanTransport` 校验 `CN == module_id`，不匹配会在握手后被拒） |
| 插件包 | 无（预装） | 内嵌 `embedded_package.{json,tar.zst}`，宿主 `package_get` 拉取并 Ed25519 验签 |
| 红外采样/去抖/事件/租约 | GPIO4、20 ms 去抖、64 条环形缓冲 | 原样保留（`node_state.c`） |
| USB 串口 console | `status` / `provision` / `enable` / `disable` / `record_*` / `events` | 原样保留；`set_wifi` 改为报 `wifi_managed_by_build_config`（Wi-Fi 改由构建期 Kconfig 决定） |

## 构建

```bash
export IDF_PATH=~/esp/esp-idf-5.5          # 或 5.5.4 SDK
source "$IDF_PATH/export.sh"

# 1) 先把签名包放进 firmware/ 根（embedded_package.*）
modules/xiaotian/firmware/prepare-package.sh <signed-package 目录>

# 2) 用 devkit 的统一入口构建（推荐；它会强制 package_transport=data）
PI_MODULE_SDKCONFIG=/path/to/private.sdkconfig \
PI_MODULE_PACKAGE_DIR=modules/xiaotian/firmware \
./module-devkit/firmware-build.sh modules/xiaotian LAN build-xiaotian-lan
```

私有 provision（token、热点密码、静态 IP）写在 `private.sdkconfig` 里，不要提交：

```
CONFIG_APP_PI_DATA_SSID="PI_MODULE_NET"
CONFIG_APP_PI_DATA_PASSWORD="..."
CONFIG_APP_PI_DATA_TOKEN="..."
CONFIG_APP_PI_DATA_STATIC_IP="192.168.50.211"
CONFIG_APP_PI_DATA_NETMASK="255.255.255.0"
CONFIG_APP_PI_DATA_GATEWAY="192.168.50.1"
```

## 烧录

分区表与 v2.1.0 一致（`nvs 0x9000`、`phy_init 0xf000`、`factory 0x10000`，app 区 3 MB）：

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  write_flash 0x0 build/bootloader/bootloader.bin \
              0x8000 build/partition_table/partition-table.bin \
              0x10000 build/xiaotian_ir_fence.bin
```

**只写 0x10000 应用分区**即可升级；不动 nvs 就不会丢已 provision 的 token/证书。

## 已知限制（截至 2026-12-14）

1. **尚未在真机验证**：Pi 与模块当前都不在线（`enp2s0` DOWN），只做到交叉/本地编译与镜像内容核对。
2. **设备上很可能有一版比仓库 v2.1.0 更新的固件**（那份源码已被删除、从未入库）。
   设备连上后先按 [`docs/REVERSE-ENGINEER-FROM-DEVICE.md`](docs/REVERSE-ENGINEER-FROM-DEVICE.md)
   读回整片、解析 `esp_app_desc` 与关键字符串、反汇编核对 GPIO/去抖/周期/字段，
   再把本工程按设备行为校准——**不要**把本工程当前值当成设备真相。
2. **插件包签名私钥不在仓库**：`module-devkit/README.md` 明确 SDK 不自带私钥、不能由公钥反推。本工程的内嵌包必须用发布私钥签；在拿到私钥前，`package_get` 链路无法在现网 Pi 上跑通。
3. **Pi 侧还需两步才算完整标准下发**（设备在线后做）：
   - 给 `module_install_helper` 补 polkit 策略（当前 `pi_terminal/packaging/` 只有 network-policy 与 worker 规则）；
   - 修正版本去重目录（去重读 `modules/<module_id>`，helper 写 `modules/<sha256>`，导致每次都重新提权）。
4. `pin_sha256` 是每台设备首次启动自签生成，**每块板不同**；以串口 `{"op":"provision"}` 输出为准，不要照抄别的板。
