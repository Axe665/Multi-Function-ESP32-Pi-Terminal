# ESP 固件工具链（ESP-IDF 5.5 / ESP32-S3）

设备侧固件（桥板 + 模块）的正式工程在 `esp/`（随主仓）与 `modules/<名>/esp/`；独立 SDK 的
`module-devkit/template/firmware/` 通过 `MODULE_SDK_DIR` 使用 SDK 自带组件，可脱离主仓构建。

## 1. 版本要求（写死，不要用 latest）

| 组件 | 版本 | 说明 |
|---|---|---|
| ESP-IDF | **5.5.x**（基线 5.5.4，本机常见安装 `~/esp/esp-idf-5.5`） | 与 `esp/` 的 `sdkconfig.defaults` 对齐 |
| mbedTLS | **3.6.5** | 随 IDF 5.5.4 提供；PBR 协议向量按此版本生成 |
| 目标芯片 | ESP32-S3（Xtensa LX7） | 桥板 LinkIt Host 与模块都用 S3 |
| 工具链 | `xtensa-esp32s3-elf-gcc`（IDF 5.5.4 自带，GCC 14.2） | `install.sh esp32s3` 自动装 |
| Python | 3.9–3.12 | `idf.py` 依赖 |

> 版本不一致的典型症状：`mbedtls/ecdsa.h` 找不到 P-256 接口、PBR 向量跑不过、
> `undefined reference to mbedtls_*`。先核对 `idf.py --version` 再查代码。

## 2. 安装（一次性）

```sh
# 1) 取 IDF 5.5.4（递归子模块，约 2.5 GB）
git clone -b v5.5.4 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
cd ~/esp/esp-idf

# 2) 只装 S3 需要的工具链
./install.sh esp32s3

# 3) 每个新 shell 都要 export
. ./export.sh
idf.py --version        # 应输出 ESP-IDF v5.5.4
```

离线机器：在联网机器上把 `~/.espressif` 整个目录和 `~/esp/esp-idf` 一起拷过去，
`export.sh` 不需要联网。

## 3. 构建

```sh
# 工程在 esp/ 下（旧文档写 esp/，等价）
export PI_MODULE_SDKCONFIG=$PWD/sdkconfig.private     # 私有配置，不入库
./build_scripts/build_esp32.sh S3_Pi_Module
./build_scripts/build_esp32.sh S3_PiBridge_LinkIt_Host
```

示例/模板固件（`modules/<名>/esp/`、`module-devkit/template/firmware/`）需要显式指向组件 SDK：

```sh
. ~/esp/esp-idf-5.5/export.sh
export MODULE_SDK_DIR=$PWD/module-devkit/sdk
# 示例模块（工程自带 main/idf_component.yml 声明 espressif/mdns）：
cd modules/smart-planter/esp
idf.py -B build set-target esp32s3 build
```

`module-devkit/template/firmware/` 使用 `module_transport_runtime`（四种传输模式）与
`module_data_service`；模板 `sdkconfig.defaults` 默认 LAN-only（`CONFIG_BT_ENABLED=n`），
BLE/双模由 `module-devkit/firmware-build.sh` 按模式写入 `CONFIG_APP_PI_TRANSPORT_*`、
`CONFIG_APP_PI_PACKAGE_*` 与 `CONFIG_BT_ENABLED`/`CONFIG_BT_NIMBLE_ENABLED`。SDK 模板不需要
模块自己的 `ui_env`/`lvgl`/`pi_sensor_device` 依赖，只需 `idf_component.yml` 里的 `espressif/mdns`。
从空工程到四种模式固件构建可交给 `quickstart` / `firmware` 子命令，自动探测 `export.sh`：

```sh
python3 module-devkit/module_devkit.py firmware ./my-module --mode LAN
python3 module-devkit/module_devkit.py firmware ./my-module --mode BLE
python3 module-devkit/module_devkit.py firmware ./my-module --mode DUAL_BLE_FIRST
python3 module-devkit/module_devkit.py firmware ./my-module --mode DUAL_LAN_FIRST
```

`build_esp32.sh` 只做两件事：检查 `idf.py` 已在 PATH、把 `ESP_BUILD_DIR` 指到
`~/esp32_workspace/builds/<project>`。它**不会**替你 source IDF。

正式模块工程还有一层封装（仓库根执行）：

```sh
PI_MODULE_SDKCONFIG=/secure/sdkconfig \
PI_MODULE_PACKAGE_DIR=/path/to/embedded-package \
./module-devkit/firmware-build.sh modules/smart-planter BLE /path/to/build
```

该脚本要求 `PI_MODULE_SDKCONFIG` 和 `PI_MODULE_PACKAGE_DIR`（先跑
`module_devkit.py prepare-firmware` 或 `package-sign`），因为它要把签名包嵌进固件。
`quickstart` / `firmware` 子命令会为开发机自动生成本地 `.devkit/dev-sdkconfig`（无真实凭据），
`release --firmware-mode LAN|BLE|DUAL_BLE_FIRST|DUAL_LAN_FIRST --sdkconfig <私有配置>` 则用于生产配置。

## 4. 烧录与调试

```sh
idf.py -C modules/smart-planter/esp -p /dev/ttyACM0 flash monitor
```

- 桥板走 CH343（`/dev/ttyUSB0`），模块走原生 USB-Serial/JTAG（`/dev/ttyACM0`）；
- 串口被占用时先 `sudo fuser -k /dev/ttyACM0`；
- 欠压会导致烧录中途复位，先 `vcgencmd get_throttled` 确认 0x0。

## 5. 常见错误

| 现象 | 原因 | 处理 |
|---|---|---|
| `ESP-IDF is not exported; source export.sh first` | 新 shell 没 export | `. ~/esp/esp-idf/export.sh` |
| `Unknown ESP32 project` | 工程名不是 `S3_Pi_Module` / `S3_PiBridge_LinkIt_Host` | 用 `esp/` 下的目录名 |
| `mbedtls/ecdsa.h: No such file` | IDF 版本不对（不是 5.5.4） | 重新 clone `-b v5.5.4` |
| `ninja: build stopped: subcommand failed` + 找不到 `xtensa-esp32s3-elf-gcc` | 只跑了 `install.sh` 没 export | export 后再 build |
| 固件能跑但 PBR 握手失败 | 私钥/公钥与终端信任库不匹配 | 见 `docs/pbr-secure-v1/` |

## 6. 与主仓的关系

- 主仓的 `module-devkit/sdk/esp32/` 是**设备侧组件 SDK**（LinkIt、board_pins、
  data/control service、通用传输运行时 `module_transport_runtime`、diagnostics），随主仓构建与同步；
- `esp/` 是**完整固件工程**，用于桥板和模块的最终产物；
- 两者版本要一起升：组件接口变了，固件工程的 `CMakeLists.txt` 里
  `EXTRA_COMPONENT_DIRS` 指向 `module-devkit/sdk/esp32/components`。
