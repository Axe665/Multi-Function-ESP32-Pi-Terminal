# ESP 固件源码入口(ESP 模块化终端服务)

## 当前有效代码

| 目录 | 职责 |
| --- | --- |
| `modules/smart-planter/` | 当前智能盆栽环境模块：传感器、LCD、供电保护策略、LinkIt、认证 BLE/LAN、插件包嵌入 |
| `bridge/S3_PiBridge_LinkIt_Host/` | 控制桥固件；2026-10 加入 RC522 NFC 读 UID（PBR1 `rfid_card` 事件），已实机烧录验证，详见该目录 README |
| `shared/module_data_service/` | 数据面会话与插件包传输（LAN 走 TLS 1.2+ 服务端，BLE 只有 GATT 分片骨架） |
| `shared/pi_sensor_device/` | BME280、BH1750、MAX17043（含采样时间和有效标记） |
| `shared/lvgl/` | LVGL 8.4.0 运行时子集，保留原许可证 |

## 历史组件（不得用于新模块）

以下组件按保留要求不删除源码，但不再由当前花盆或啸天模块使用。设备直连和宿主预装包已从生产实现移除；原因与清单见 [legacy-module-paths.md](../docs/legacy-module-paths.md)。

- [shared/module_device_https/](shared/module_device_https/README.md)：设备直连数据面，宿主已不支持。
- [shared/module_control_service/](shared/module_control_service/README.md)：旧模块控制面，仅有旧演示模块引用。

目录布局与上游 `#73` 之后的结构一致：`bridge/<桥板工程>/`、`modules/<模块名>/`、`shared/`。
正式模块源码以 `modules/smart-planter/` 为维护入口。`modules/smart-planter/esp/` 是供外部开发者独立使用的导出副本，不依赖主仓库。

```sh
# 从仓库根目录检查正式固件与SDK副本的一致性
python3 tools/sync_module_devkit.py --check
```

归并后已用 ESP-IDF 5.5.4 验证正式工程 LAN 构建与 SDK 示例 LAN 构建均通过；本轮仅整理和编译，没有烧录设备。

## 构建

加载 ESP-IDF 5.5.4，提供私有配置和 SDK 生成的签名嵌入包后：

```sh
export PI_MODULE_SDKCONFIG=/secure/sdkconfig
export PI_MODULE_PACKAGE_DIR=/path/to/embedded-package
build_scripts/build_pi_module_variant.sh LAN /path/to/module-lan-build
```

不自动烧录。模块板与控制桥必须按 USB by-id 分辨；Flash、分区及备份必须在每次烧录前核对。私有配置不在本次合并中覆盖。

## 历史参考包

2026-10-18 的历史交接包已移至归档目录 [`docs/archive/`](../docs/archive/README.md)，包含当时的完整源码、配置和镜像。**不是当前正式构建入口**，仅作追溯，也不再更新。最新模块业务、保护逻辑和页面开发说明以当前工程及 SDK 示例为准。

## 电源保护边界

供电来源未知时不自动低压休眠，避免直接供电误关机；必须用电池保护硬件兜底。可靠供电来源识别需要实际 PG/VBUS 检测接线，大按键硬件断电尚未接入。仅有 MAX17043 不足以判定整机供电来源。
