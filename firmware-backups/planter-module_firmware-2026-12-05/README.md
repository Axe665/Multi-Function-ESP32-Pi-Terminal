# 花盆模块固件备份（设备在跑的版本）

- **构建时间**：`Dec  5 2026 19:28:00`（取自镜像内嵌 `esp_app_desc`）
- **version**：`pre-touch-fix-2026-11-24-122-g5`
- **project_name**：`module_firmware`
- **IDF**：`v5.5`
- **来源**：2026-12-14 00:39 从设备 flash 整片读回，母本在工作区根
  `firmware-backups/planter-7c4fad1cc074-20261214/`

## 文件

| 文件 | 大小 | 说明 |
|---|---:|---|
| `app-factory.bin` | 1,536,000 | factory 分区镜像（含 app），= 整片 `0x10000..0x187000` |
| `bootloader.bin` | 32,768 | `0x0..0x8000` |
| `partition-table.bin` | 4,096 | `0x8000..0x9000` |
| `SHA256SUMS` | — | 上述三个文件的 sha256 |

## 这里故意不放的两样东西

- `full-flash-16MB.bin`（16 MB 整片）与 `nvs.bin`：**含板级私有 provision**
  （Wi-Fi 凭据、`CN=80` 私钥），不进版本库。需要整片回滚时从工作区根那份取。
- 构建中间物（`build/`、`sdkconfig`）：不入库。

## 回滚 / 升级

只写应用分区即可保留 NVS 身份：

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  write_flash 0x10000 app-factory.bin
```

## 为什么不是“从源码重建”

设备固件版本串指向 tag `pre-touch-fix-2026-11-24`，该 tag 只存在于回收站的
`Multi-Function-ESP32-Pi-Terminal-2026-11-27.bundle`，当前仓库历史被重写过，
`git cat-file` 取不到对应提交。因此**当前仓库源码无法精确复现这份固件**：
`modules/smart-planter/firmware/` 能编出新固件，但它不等于设备上正在跑的这一版。
需要源码级复现时，先把 bundle 里的 tag 恢复出来再构建。
