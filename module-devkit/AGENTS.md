# AGENTS.md — module-devkit（模块开发者工具包）

本目录是独立模块 SDK。开发者 / AI 拿到的目标是：**按 CLI 一步步完成一个模块，无需 Pi 实机辅助即可跑完离线开发流程**：

```
init → （写代码）→ validate/schema → test → build → package-sign → verify → mock → firmware
```

完整流程由 `quickstart` 串联。详细命令与能力边界见 [README.md](README.md)、[AI-CODING-GUIDE.md](docs/AI-CODING-GUIDE.md) 与 [PHYSICAL-PI-TEST.md](docs/PHYSICAL-PI-TEST.md)。

## 推荐命令

```sh
python3 module_devkit.py doctor
python3 module_devkit.py quickstart ./my-module --module-id 200 --name "我的模块" \
  --transport LAN --non-interactive
# 交互式运行可省略参数；也可 --stop-after <step> 或单独调用子命令：
# init / validate / schema check / test / build / package-sign / verify / mock / firmware
```

- `quickstart` 自动探测本机 Qt 6.5.3（或 `--qt-prefix` / `ORPI_HOST_QT`），自动探测 ESP-IDF `export.sh`（或 `--idf-export`；`--skip-firmware` 可跳过固件）。
- 没有 Pi 实机时也会在 `<project>/.devkit/` 自动生成**本地开发密钥、开发 token、开发用 sdkconfig**；这些目录与文件已 gitignore，绝不入库。
- 开发机上没有 aarch64 Qt/SDK 时默认 `--arch native`（x86_64）只用于离线验证；**生产 Pi 的主机插件与固件必须用 `--arch aarch64` 及对应 SDK 构建**。

## 模板与传输

- `template/` 固件已改用 `module_transport_runtime` + `module_data_service`，可选择四种传输模式：`LAN`、`BLE`、`DUAL_BLE_FIRST`、`DUAL_LAN_FIRST`；不要再使用过时的 `module_control_service`，也不要复制花盆/啸天的产品业务代码。
- `manifest.json` 仍面向 `pi_module_api.h` v3（`platform_api=2`、`min_host_api=3`、`data_schema`）。
- `firmware-build.sh` 与 `release --firmware-mode` 的模式映射：`LAN→fixed_hotspot_lan`、`BLE→fixed_ble`、`DUAL_BLE_FIRST→dual_ble_first`、`DUAL_LAN_FIRST→dual_lan_first`；包通道 LAN/双模为 `data`，BLE 默认 `hotspot_lan`。
- 模板 QML 的建议入口保持“打开只展示已有内容/加载历史，只有显式点击生成按钮才请求”；不要改回打开即自动请求。

## 硬边界

- **生产信任链不变**：本地开发密钥只在 `.devkit/keys/`；开发包不能直接安装到生产 Pi，除非生产 Pi 显式配置了对应开发公钥。生产交付必须用生产私钥重新签名。
- **不提交任何真实私钥、token、WiFi 密码、私有 sdkconfig、嵌入包、构建产物或设备备份**；生成物只放 `.devkit/`、`build*/`、`dist/`、`/tmp` 等 gitignore/临时位置。
- **不改宿主业务协议、桥板协议、NFC 或 `pi_module_api.h`**；`module-devkit/sdk/` 是主仓库 canonical 源码的导出副本，改 `esp/shared/` 或 `pi_terminal/tools/` 后必须用 `python3 tools/sync_module_devkit.py --write` 同步并通过 `--check`。
- **mock 边界**：LAN mock 走真实 TLS 1.2+ 指纹固定 + `session_open`/`package_get`/`data` 回环闭环；BLE/双模的本地 mock 只到构建、签名、包验证与 `module-transport-v1` 协议帧层（双模额外覆盖 LAN lane）。真实 BlueZ/GATT/SMP 配对与 `0xB1` 挑战应答必须真机验收，不能把 mock 写成 BLE 实机通过。
- **不烧录/连接真机**，除非用户明确授权并确认目标与回滚方式。

## 测试与提交

```sh
python3 -m unittest discover -s module-devkit/tests -p 'test_*.py' -v
# 全量测试（需要 Qt 6.5.3 / ESP-IDF 时实际构建；缺失环境会明确 skip）
```

自动化测试覆盖：模板结构/四模式映射、quickstart 各步骤、package-sign/verify（篡改/错密钥拒绝）、mock LAN/TLS 闭环、BLE/双模协议帧层边界。提交前确认 `git diff --check`、测试真实通过，提交信息用中文 conventional commit 说明实际测试矩阵与未覆盖项。
