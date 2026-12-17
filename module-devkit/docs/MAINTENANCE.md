# SDK源码归属与维护

> 路径说明：上游 `#73` 把固件从 `sdk/esp-firmware/` 提升为仓库根 `esp/`，本仓库已同步；
> 外部仓库 [gggitj/ESP-Modular-Terminal-Service](https://github.com/gggitj/ESP-Modular-Terminal-Service) 里的相对路径不受影响。


## 正式工程与独立SDK

- 仓库正式模块（主机插件 + QML + 固件）：`modules/<目录名>/`，固件在其 `esp/`。
- 共享传感器、数据面及LVGL：`esp/shared/`。
- SDK只保留组件与模板：`module-devkit/sdk/` 是 `esp/` 的导出副本，示例工程已并入 `modules/`。
- SDK通用模板、CLI、AI引导属于SDK本身，不覆盖到正式ESP工程。

为满足外部开发者拿不到主仓库的条件，SDK不能通过符号链接或相对主仓库路径引用正式固件；部分源文件必须随包提供。它们是有清单的导出副本，不是两个并行维护分支。

## 同步工具（仅主仓库维护者使用）

全仓只有一份同步工具，方向固定为「`esp/` 正式源码 → `module-devkit/` 里的导出副本」：

```sh
python3 tools/sync_module_devkit.py --check
python3 tools/sync_module_devkit.py --write
```

- 源：`modules/smart-planter/esp/components/`（`linkit_sdk`、`board_pins`、`diagnostics`）、
  `esp/shared/`（`module_data_service`、`module_control_service`、`module_transport_runtime`）、
  `pi_terminal/src/modules/api/pi_module_api.h`、`pi_terminal/tools/{package_tool.py,mock_module.py}`。
- 其中 `module_control_service` 是过时的控制面组件，随源码保留和同步，不对新模块开放（模板固件已改用
  `module_transport_runtime`）；设备直连组件 `module_device_https` 已删除，不再随 SDK 导出。
  清单见 [legacy-module-paths.md](../../docs/legacy-module-paths.md)。
- 目标：`module-devkit/sdk/`（SDK 组件与头文件）。
- 清单：`module-devkit/sdk/SOURCE-MANIFEST.json`，逐文件记录源路径与 SHA256。
- `ctest -R module_devkit_sync_check` 已接入同一检查。
- 不进同步清单的 devkit 自有文件：`module_devkit.py`、`firmware-build.sh`、`mock-device.py`、
  `ai_guide.py`、`tools/mock_client.py`、`template/`、`tests/`、`docs/`、`AGENTS.md`。其中
  `template/firmware/` 是模板固件（使用运行时组件，不逐字复制产品模块），`tools/mock_client.py`
  是只在开发机 mock 闭环里使用的客户端；`tools/package_tool.py` 与 `mock_module.py` 则必须与
  主仓 `pi_terminal/tools/` 同源同步（`package_tool.py` 的 `verify` 子命令也是两侧一起改）。

`--check` 遇到「源与副本内容不同」会打 `different SDK copy (not overwritten)`：先判断该改
哪一侧（改源后 `--write` 收敛，还是副本侧被手工改过应先合并），再决定是否写。这正是把
`package_tool.py` 这类会两边演进的工具纳进清单的原因。

上游曾另有第二份同步工具 `tools/sync_sdk_devkit.py`（根 `module-devkit/` →
`sdk/esp-firmware/module-devkit/`）。`#73` 删掉 `sdk/` 后它已没有目标目录，本轮已从仓库移除；
旧文档里若还写它，按本文件为准。

- `--check` 只读。
- `--write` 只更新尚未被手工修改的已登记副本，或新增缺失文件。
- SDK副本与上次登记哈希不符时拒绝覆盖，需维护者先审查合并。
- 多余文件只报告，不自动删除；不复制 sdkconfig、密钥或嵌入包。
- 数据面能力：LAN 已是 TLS 1.2+ 服务端（`module_data_tls.c`）+ 自签证书指纹钉扎 + token，
  导出副本已带上，可对接当前 Pi。BLE 按 [module-ble-transport.md](../../docs/design/module-ble-transport.md)
  契约对齐：NimBLE SMP（LE Secure Connections + bonding）、加密链路 + GATT 写特征加密标志、
  `0xB1‖challenge` 的 HMAC-SHA256 挑战应答，以及只经 LAN TLS `ble_pair` 下发的 32 字节会话
  密钥。导出副本需与正式源码同步后再验收；不要把 LAN 的实机结果当成 BLE 结果。
- 模块固件的顶层/main CMake 与模板各有必要差异：正式工程使用仓库组件及外部包目录；模板使用 SDK 自带组件及构建脚本准备的包文件。它们不做逐字同步。

## SDK目录说明

- 根目录保留稳定CLI入口、`AGENTS.md`、`README.md` 与 `quickstart`/`build`/`package-sign`/`verify`/`mock`/`firmware` 子命令，避免移动脚本破坏独立使用命令。
- `docs/` 集中开发流程、ESP 工具链及验收文档。
- `tests/` 放 devkit 自动化测试（模板结构、四模式映射、quickstart 流程、签名/验签、mock 边界）；
  需要 Qt/ESP-IDF 的用例在环境缺失时明确 skip。
- 模块测试留在各自的 `modules/<名>/tests/`，SDK 不复制测试产物。
- `template/` 固件已改用 `module_transport_runtime` + `module_data_service`（四模式 Kconfig 与
  `firmware-build.sh` 对齐），不再使用过时的 `module_control_service`；模板只保留演示采样与命令分发，
  不复制花盆/啸天产品代码。
- 本地开发密钥、开发 token 与开发 sdkconfig 由 `quickstart`/`package-sign`/`firmware` 生成在工程
  `.devkit/` 下（模板 `.gitignore` 已忽略）；不得写入仓库、Docs 或 SDK 分发内容。
- LCD长期测试随固件放在 `modules/smart-planter/esp/components/ui_env/tests/`；字体C数组、来源清单、Roboto及Noto许可证完整保留，目标文案为简体中文。
- 模块签名包不放在 SDK；按模块归位到 `modules/<模块>/artifacts/`，可能含私有设备配置，不随 SDK 分发。
- 分发SDK源码时排除本机临时产物、生成的嵌入包、构建目录、缓存和任何私有配置。LVGL许可证必须保留。
