# SDK源码归属与维护

> 路径说明：上游 `#73` 把固件从 `sdk/esp-firmware/` 提升为仓库根 `esp/`，本仓库已同步；
> 外部仓库 [gggitj/ESP-Modular-Terminal-Service](https://github.com/gggitj/ESP-Modular-Terminal-Service) 里的相对路径不受影响。


## 正式工程与独立SDK

- 仓库正式模块固件：`esp/modules/smart-planter/`。
- 共享传感器、数据面及LVGL：`esp/shared/`。
- SDK示例的固件：`module-devkit/examples/smart-planter/firmware/`，是正式源码的独立导出副本。
- 主机插件、QML及其业务测试：只在SDK示例维护，不放进ESP执行代码。
- SDK通用模板、CLI、AI引导属于SDK本身，不覆盖到正式ESP工程。

为满足外部开发者拿不到主仓库的条件，SDK不能通过符号链接或相对主仓库路径引用正式固件；部分源文件必须随包提供。它们是有清单的导出副本，不是两个并行维护分支。

## 同步工具（仅主仓库维护者使用）

全仓只有一份同步工具，方向固定为「`esp/` 正式源码 → `module-devkit/` 里的导出副本」：

```sh
python3 tools/sync_module_devkit.py --check
python3 tools/sync_module_devkit.py --write
```

- 源：`esp/modules/smart-planter/components/`（`linkit_sdk`、`board_pins`、`diagnostics`、`lcd_st7789`、
  `ui_env`、`power_guard`）、`esp/modules/smart-planter/`（`main/main.c`、`main/Kconfig.projbuild`、
  `partitions.csv`）、`esp/shared/`（`module_data_service`、`module_control_service`、
  `module_device_https`、`pi_sensor_device`、`lvgl`）、`pi_terminal/src/modules/api/pi_module_api.h`、
  `pi_terminal/tools/{package_tool.py,mock_module.py}`。
- 目标：`module-devkit/sdk/`（SDK 组件与头文件）与 `module-devkit/examples/smart-planter/firmware/`（示例固件）。
- 清单：`module-devkit/sdk/SOURCE-MANIFEST.json`，逐文件记录源路径与 SHA256。
- `ctest -R module_devkit_sync_check` 已接入同一检查。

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
  导出副本已带上，可对接当前 Pi；BLE 只有 GATT 分片，宿主强制的 `0xB1` 挑战应答
  固件侧尚未实现，BLE 业务会话当前不可用。两件事不要混谈。
- 固件顶层/main CMake 各有必要差异：正式工程使用仓库组件及外部包目录；SDK示例使用自带SDK组件及构建脚本准备的包文件。它们不做逐字同步。

## SDK目录说明

- 根目录保留稳定CLI入口和README，避免移动脚本破坏独立使用命令。
- `docs/` 集中开发流程及验收文档。
- `examples/smart-planter/tests/` 保存长期原生回归及QML布局预览，不复制测试产物。
- LCD长期测试随固件放在 `examples/smart-planter/firmware/components/ui_env/tests/`；字体C数组、来源清单、Roboto及Noto许可证完整保留，目标文案为简体中文。
- `artifacts/` 仅保存本机有效发布产物，固件可能含私有设备配置，已gitignore。
- 分发SDK源码时排除 `artifacts/`、生成的嵌入包、构建目录、缓存和任何私有配置。LVGL许可证必须保留。
