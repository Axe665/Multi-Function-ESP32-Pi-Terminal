# 模块开发者工具包

> 路径说明：旧文档里的 `esp/...` 现位于 `sdk/esp-firmware/esp/...`（完整仓库快照随主仓分发）。外部仓库
> [gggitj/ESP-Modular-Terminal-Service](https://github.com/gggitj/ESP-Modular-Terminal-Service) 里的相对路径不变。


面向固定 ESP32-S3 / LinkIt / Pi 终端平台的独立 SDK。复制本目录即可开发，不需要主仓库源码。主机 `.so` 在 Pi 上运行，ESP 负责传感器、控制面、数据面及插件包提供。

## 能力边界（先读）

这份公开 SDK 覆盖“打包、签名、验签、清单校验、明文 mock 联调”，**不等于**能直接
对接当前 Pi 终端：

- Pi 的 LAN 业务面强制 **TLS 1.2+ + 证书指纹 pin + CN == module_id**；
- Pi 的 BLE 业务面强制 **32 字节 session key + `0xB1‖challenge` HMAC 挑战应答**；
- 公开 SDK 的 ESP 数据面仍是裸 TCP / 无 HMAC 实现（`module_data_service`）。

因此用本 SDK 的 `examples/` 或 `template/` 构建的固件，在当前 Pi 上会停在
`session_ready` 之前。正式 `esp/S3_Pi_Module` 是否已带安全数据面不在本快照内；
在补齐前，请把本文的“离线包验证”与“业务面联调”分开验收。

另外注意：BLE 示例配置的 write/notify UUID 是
`9b860002-214c-4de0-a9f4-f70e6a100002` / `9b860003-214c-4de0-a9f4-f70e6a100003`；
此前示例误写成两个 `…100001`，按旧示例接真实硬件会找不到特征（已修）。

## 目录导航

| 路径 | 内容 |
| --- | --- |
| `module_devkit.py` | 初始化、环境检查、校验、资源整理、签名发布、准备固件嵌入包 |
| `firmware-build.sh` | 构建指定模块工程的固定 BLE/LAN 变体，不烧录 |
| `ai_guide.py` | 为模块生成 AI 开发上下文 |
| `mock-device.py` | 本机回环 TCP/HTTP 模拟设备入口 |
| `sdk/include/` | 稳定主机 C ABI 和 C++ 辅助头文件 |
| `sdk/esp32/` | 独立 LinkIt、控制面、业务数据面、标准板组件 |
| `template/` | 新模块的最小双端工程模板 |
| `examples/smart-planter/` | 完整环境模块：植物图示、日/周温度历史、电量、LCD与供电保护策略 |
| `tools/` | 自带的签名/验签配包器和模拟协议实现 |
| `docs/` | AI 分阶段指南、物理验收清单、SDK维护与同步说明 |
| `artifacts/` | 本机比赛构建产物。**`.gitignore` 已列出该目录，但已跟踪的文件不受其保护**——当前这些文件仍随仓库分发；含私有 provision 的固件在 B-07 核查与处置完成前不得再分发 |

### 主要文档

- [AI coding 引导](docs/AI-CODING-GUIDE.md)
- [物理 Pi 验收清单](docs/PHYSICAL-PI-TEST.md)
- [SDK 与正式 ESP 源码的维护关系](docs/MAINTENANCE.md)
- [智能盆栽完整示例](examples/smart-planter/README.md)
- [智能盆栽已测/未测范围](examples/smart-planter/VALIDATION.md)
- [简体中文LCD布局与颜色传输](examples/smart-planter/firmware/components/ui_env/LCD-DESIGN.md)
- [中文字体、许可证及生成方式](examples/smart-planter/firmware/components/ui_env/fonts/README.md)

## 从零开始

下面从 SDK 目录执行；在主仓库中先 `cd module-devkit`。

```sh
python3 module_devkit.py doctor
python3 module_devkit.py init /path/to/my-module --module-id 200 --name "我的模块"
python3 ai_guide.py /path/to/my-module --module-id 200 --transport LAN
python3 module_devkit.py validate /path/to/my-module
```

**数据格式（P1，可选）**：模块需要在 `manifest.json` 顶层声明 `data_schema`。SDK 提供三个离线命令：

```sh
python3 module_devkit.py schema init  /path/to/my-module
python3 module_devkit.py schema check /path/to/my-module
python3 module_devkit.py schema check /path/to/my-module --strict
python3 module_devkit.py schema migrate /path/to/my-module --to 2
```

`schema init` 只生成草稿，字段类型/required/范围仍需人工确认。`schema check` 解析 `appData.append` / `appendSample/Measurement/Reading` 的参数：对象字面量、`const payload = {...}`、`payload.field = ...`、`...base` 展开、`Object.assign`、同文件/跨文件函数返回值，以及 C++ 的 `QJsonObject` / `QVariantMap` + `appData.append(...)` / 裸 `appendSample(...)`。C++ 只取字段名，不猜类型；`emit_event` 的载荷是线上遥测，不属于 `data_schema`，不参与字段校验。动态键、无法静态解析的函数返回值会打印 `[WARN]`；`--strict` 下按失败处理。它仍是静态近似，不是编译器级分析；宿主运行时 `DataSchema::validateRecord` 是最终防线。`schema migrate` 默认只加字段；删/改字段必须加 `--force`，执行前会打印受影响字段清单。宿主已切 `PI_MODULE_API_VERSION=3`：缺 `data_schema`、`platform_api=2` 或 `min_host_api=3` 的包在加载前拒载。

让 AI 阅读生成的 `AI-CONTEXT.md` 和 `docs/AI-CODING-GUIDE.md`。最小模板不是完整业务实现；希望直接参考真实传感器、图示、历史存储和测试时，阅读智能盆栽示例。

**模块身份不能随意改后就保证接入。** 模块 ID、实例、地址、token 必须与既有 Pi profile 的接受范围一致；本项目实测智能盆栽使用 module_id=80。不修改 Pi 配置的前提下，应沿用已 provision 的身份及签名链。

## 主机构建与资源整理

```sh
cmake -S /path/to/my-module -B /path/to/host-build \
  -DMODULE_SDK_DIR="$PWD/sdk" \
  -DCMAKE_TOOLCHAIN_FILE=/path/to/pi-aarch64-toolchain.cmake
cmake --build /path/to/host-build --parallel 4
python3 module_devkit.py stage /path/to/my-module /path/to/host-build \
  /path/to/package --arch aarch64
```

`stage` 核对实际 ELF 架构并收集整个 QML 目录，不只收集入口页面。输出目录必须为空，避免混入旧资源。Pi 插件需要 ARM64；本机 x86_64 库不能当作 Pi 产物。

## 签名与固件

```sh
python3 tools/package_tool.py build /path/to/package /path/to/signed /secure/private.pem aarch64
python3 tools/package_tool.py install-local /path/to/signed /secure/public.pem /path/to/test-cache 80 aarch64
python3 module_devkit.py prepare-firmware /path/to/signed /path/to/embedded
export PI_MODULE_SDKCONFIG=/secure/sdkconfig
export PI_MODULE_PACKAGE_DIR=/path/to/embedded
./firmware-build.sh /path/to/my-module LAN /path/to/firmware-build
```

签名可留在持有私钥的机器上完成。示例中的 `80` 应与实际模块一致；BLE和LAN使用独立构建目录。固件构建会将嵌入包复制到目标工程的 `firmware/`，这些生成文件已忽略。

也可使用 `module_devkit.py release PROJECT OUTPUT KEY --arch aarch64 --toolchain TOOLCHAIN --firmware-mode LAN --sdkconfig CONFIG` 完成构建和配包闭环。需要本机可读取签名私钥；不希望私钥离开 Pi 时，使用上面的 `stage` 和分离签名流程。

## 平台规则与边界

- 控制面走 LinkIt/PBR1；业务只走认证 BLE 或固定 Pi 热点 LAN/TCP，不跨模式回退。
- `attach` 不是业务就绪；认证、身份、序号及 `session_ready` 都通过才算建立会话。
- 沿用 Pi 当前发布公钥时无须修改 Pi 配置；包须由匹配私钥签名。SDK不自带私钥，不能凭公钥生成匹配私钥。
- 可脱离实机开发、构建和签名，前提是已有工具链与匹配私钥；最终硬件验收仍需实机。
- `pi_module_stop()` 同步停止所有线程、定时器、回调和发送后才允许卸载。
- 没有可靠外部电源检测接线时，供电来源为 unknown；不能用电池电量计推断USB供电。硬件过放保护、自锁按钮及真正切电不是软件或SDK可以替代的。
- 不自动刷写ESP、不改Pi信任配置、不停止终端服务。私有配置、密钥及Flash备份不公开分发。
