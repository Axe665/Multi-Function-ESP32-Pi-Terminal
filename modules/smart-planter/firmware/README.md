# 花盆模块固件（module_firmware 形态）

这是现场设备上实际在跑的固件形态：`project(module_firmware)`，组件来自
`module-devkit/sdk/esp32/components`，而不是上一级 `esp/` 里的 `s3_pogo_device`。

判断依据不是猜的：备份出来的设备固件里带着编译期 `__FILE__` 字符串
`.../module-devkit/sdk/esp32/components/linkit_sdk/src/roles/linkit_device.c`，
说明它就是用 devkit 那份 linkit_sdk 编出来的。

## 和 `../esp/` 的关系

| | `../esp/`（旧形态） | 本目录（现场形态） |
|---|---|---|
| project | `s3_pogo_device` | `module_firmware` |
| linkit_sdk 来源 | `modules/smart-planter/esp/components/linkit_sdk` | `module-devkit/sdk/esp32/components/linkit_sdk` |
| 共享组件 | `esp/shared/module_data_service` 等 | `module-devkit/sdk/esp32/components/*` |
| main.c | 自己的 | **复用** `../esp/main/main.c`（不复制） |

两份并存，改 main.c 只改一处。

## 构建

```bash
# 1. 准备内嵌签名包（必须在编译前）
./prepare-package.sh

# 2. 配置 + 编译
source ~/esp/esp-idf-5.5/export.sh
idf.py -B build set-target esp32s3
idf.py -B build build
```

`prepare-package.sh` 从 `module-devkit/artifacts/smart-planter-3.0.0/signed-package/`
取 `package.json` / `package.tar.zst`，改名成 `main/embedded_package.*`。
这两个文件含本机私有 provision 配置，已在 `.gitignore` 里，不进版本库。

## 烧录

只烧 app 分区即可，不动 bootloader / 分区表 / nvs：

```bash
esptool --port /dev/ttyACM0 --baud 460800 write_flash 0x10000 build/module_firmware.bin
```

分区表与 `../esp/partitions.csv` 逐字节一致（nvs 0x9000/0x6000、phy_init 0xf000/0x1000、
factory 0x10000/0x177000），所以不需要重刷分区表。

## 已知限制

- 模块侧心跳周期 1000 ms 大于本端有线看门狗 `LINKIT_WIRED_RX_SILENCE_TIMEOUT_MS`
  的 800 ms，链路存活完全依赖 Host 每 200 ms 的 keepalive；Host 节奏一变就会掉线。
- 模块侧不读 DET，只被动等 `WHO?`；Host 不主动握手时模块永远停在 WIRELESS。
- ESP-NOW 兜底在本固件里是死代码（`ownership` 恒为 `DISABLED`）。

## 设备当前运行的固件不在本仓库（2026-12-14 核对）

仓库里**没有**设备上正在跑的那一版可烧镜像：`module-devkit/artifacts/smart-planter-3.0.0/firmware/`
已于 2026-12-14 删除，现存名为 `module_firmware.bin` 的副本其实是 `s3_pogo_device`
（Oct 19 构建）的旧形态。

设备固件是 `Dec  5 2026 19:28:00` 构建的 `module_firmware`
（version `pre-touch-fix-2026-11-24-122-g5`，IDF v5.5），已从 flash 整片读回并归档：

- `firmware-backups/planter-module_firmware-2026-12-05/`（app / bootloader / 分区表 + SHA256SUMS）

**从当前源码无法精确复现它**：该版本串指向 tag `pre-touch-fix-2026-11-24`，只存在于
回收站的 `Multi-Function-ESP32-Pi-Terminal-2026-11-27.bundle`，当前仓库历史被重写过。
需要源码级复现时，先从 bundle 恢复该 tag 再构建；不要拿本目录的新构建冒充设备版。

