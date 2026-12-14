# 啸天红外护栏 v3.0.0 固件（标准模块形态）

- **构建时间**：`Dec 14 2026 11:44:00`（镜像内嵌 `esp_app_desc`）
- **version**：`3.0.0`；**project_name**：`xiaotian_ir_fence`；**IDF**：`v5.5`
- **源码**：`modules/xiaotian/firmware/`（`project(xiaotian_ir_fence VERSION 3.0.0)`）
- **形态**：LinkIt 控制面 + `module_data_service` LAN TLS **4580**，
  `module_config` 为标准 4 字段 + `pin_sha256`（不含 `business_adapter` / `https_port`）

## 文件

| 文件 | 大小 | 说明 |
|---|---:|---|
| `xiaotian_ir_fence.bin` | 1,036,448 | 应用镜像（factory，烧 `0x10000`） |
| `bootloader.bin` | 21,088 | `0x0` |
| `partition-table.bin` | 3,072 | `0x8000`（与 v2.1.0 相同：nvs 0x9000/ph​y 0xf000/factory 0x10000/0x300000） |
| `SHA256SUMS` | — | 三个 bin 的 sha256 |

## ⚠️ 内嵌插件包是占位

本镜像内嵌的 `embedded_package.json` 是**占位文件**：发布签名私钥不在仓库
（`module-devkit/README.md`：“SDK 不自带私钥，不能凭公钥生成匹配私钥”），
所以 `package.json` 没有合法 Ed25519 签名。`package.tar.zst` 是真实打包内容
（`libxiaotian_module.so` + manifest + `qml/`，40 KB）。

拿到发布私钥后重做：

```bash
python3 module-devkit/module_devkit.py stage modules/xiaotian \
    pi_terminal/build-aarch64-clang/modules/xiaotian/package /tmp/xt-stage --arch aarch64
python3 module-devkit/tools/package_tool.py build /tmp/xt-stage /tmp/xt-signed <private.pem> aarch64
modules/xiaotian/firmware/prepare-package.sh /tmp/xt-signed
# 重新构建固件，把新镜像覆盖本目录
```

## 烧录

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 xiaotian_ir_fence.bin
```

## 与 v2.1.0 的镜像级差异（strings 核对）

| 串 | v2.1.0 | v3.0.0 |
|---|---:|---:|
| `business_adapter` | 1 | **0** |
| `https_port` | 1 | **0** |
| `8443` | 3 | **0** |
| `module-transport-v1` / `fixed_hotspot_lan` / `pin_sha256` | 1 / 1 / 2 | 1 / 1 / 2 |

## 未完成（设备在线后必须补）

1. 换成真实签名包（见上）。
2. Pi 侧给 `module_install_helper` 补 polkit 策略，并修正版本去重目录
   （去重读 `modules/<module_id>`、helper 写 `modules/<sha256>`）。
3. 真机回归：attach → `session_ready` → `package_get` → 验签 → 首次信任 → 页面数据。
