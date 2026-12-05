# SDK源码归属与维护

> 路径说明：旧文档里的 `esp/...` 现位于 `sdk/esp-firmware/esp/...`（完整仓库快照随主仓分发）。外部仓库
> [gggitj/ESP-Modular-Terminal-Service](https://github.com/gggitj/ESP-Modular-Terminal-Service) 里的相对路径不变。


## 正式工程与独立SDK

- 仓库正式模块固件：`sdk/esp-firmware/esp/S3_Pi_Module/`。
- 共享传感器、数据面及LVGL：`sdk/esp-firmware/esp/shared/`。
- SDK示例的固件：`module-devkit/examples/smart-planter/firmware/`，是正式源码的独立导出副本。
- 主机插件、QML及其业务测试：只在SDK示例维护，不放进ESP执行代码。
- SDK通用模板、CLI、AI引导属于SDK本身，不覆盖到正式ESP工程。
- 用户提供的 `esp/ESP32_Env_Module_Firmware_20261018/` 保留为历史参考，不是当前维护入口。

为满足外部开发者拿不到主仓库的条件，SDK不能通过符号链接或相对主仓库路径引用正式固件；部分源文件必须随包提供。它们是有清单的导出副本，不是两个并行维护分支。

## 同步工具（仅主仓库维护者使用）

从主仓库根目录运行：

```sh
python3 tools/sync_module_devkit.py --check
python3 tools/sync_module_devkit.py --write
# 根 module-devkit -> sdk/esp-firmware/module-devkit 的白名单同步
python3 tools/sync_sdk_devkit.py --check
python3 tools/sync_sdk_devkit.py --write
```

工具使用明确映射，校验每个源文件和副本SHA256，清单位于 `module-devkit/sdk/SOURCE-MANIFEST.json`（与 `sdk/esp-firmware/module-devkit/SYNC-MANIFEST.json` 是两份不同的清单，别混）。
主仓库快照若没有 `esp/`（独立仓库），缺失的 canonical source 会输出 `SKIP` 而不是
让整条闸门失败；仍会校验 `pi_module_api.h`、`package_tool.py`、`mock_module.py`
三份实际存在的副本。`ctest -R module_devkit_sync_check` 已接入同一检查。

`sync_sdk_devkit.py` 的白名单覆盖的是「SDK 用户实际用到的东西」，不只是 CLI：

- CLI 与文档：`module_devkit.py`、`README.md`、`docs/AI-CODING-GUIDE.md`；
- API 头文件：`pi_module_api.h` **和** `pi_module_sdk.h`。后者是 v2/v3 新能力
  （`network_request` / `file_request` / `data_directory`）的安全封装，漏同步会让
  SDK 用户拿到只有 `send_json`/`publish`/`log` 的旧版；
- 模板工程整包：`template/CMakeLists.txt`（Qt 6.5.3 门槛）、`module.cpp`、
  `qml/ModulePage.qml`、`tests/module_test.cpp`、`manifest.json`、`module_manifest.h.in`；
- 交叉工具链：`toolchain/module-aarch64.cmake`。

模板与工具链必须同步，否则独立 SDK 会给出「不带 Qt 6.5.3 门槛、没有交叉工具链」
的旧模板——使用者照着老版本开发，编出来的模块与当前宿主的 6.5.3 运行时对不上。
这就是把模板和工具链放进白名单、而不是只同步 CLI 的原因。

**白名单之外的两份副本不要当成可用产物**：

- `sdk/esp-firmware/module-devkit/sdk/esp32/components/`：其中的 `module_data_service`
  还是**旧明文版**（没有 `module_data_tls.c`），没有同步工具覆盖它。它不会被
  `--check` 发现，也没有消费者——需要 ESP 组件请用
  `sdk/esp-firmware/esp/shared/`（正式）或 `module-devkit/sdk/esp32/components/`
  （SDK 分发给模板用的那份，`module_data_service` 已是 TLS 版）。
- `sdk/esp-firmware/module-devkit/examples/`：随模板一起同步，但**不是**验收对象；
  验收一律以根 `module-devkit/examples/` 为准。

改动这三个地方时先问一句“谁会加载它”，避免出现“改了一份、跑的是另一份”的
情况（这已经真实发生过一次：身份代码改进旧副本，构建用的那份没变）。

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
