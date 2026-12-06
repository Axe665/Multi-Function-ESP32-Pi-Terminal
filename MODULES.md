# 模块索引

本表是模块命名与身份的**唯一权威**。目录、`manifest.id`、中文名、`module_id` 必须一起改，并同步跑
`python3 -m unittest tools/tests/test_modules_index.py`。

- 目录名：英文 kebab-case 产品名，全部放在仓库根的 `modules/<目录名>/`：
  `qml/`（页面）、`src/`（主机插件 C++）、`esp/`（有固件时）、`tests/`。
  `tools/tests/test_modules_index.py` 会校验本表的登记与 README。
- `manifest.id`：包命名空间，`<命名空间>.<功能>`；`name` 是终端上显示的中文名。
- `module_id`：1–255，必须落在目标 Pi profile 的接受范围内，不能只改这里就假设能接入。
- 形态：**完整双端**（ESP 固件 + 主机插件 + QML）、**仅主机**（没有 ESP 固件）、**独立产品**（不是模块包）。
- 构建基线：模块 SDK 为 **Qt 6.5.3 / API v3**（`platform_api=2`、`min_host_api=3`、必须有
  `data_schema`）。宿主已在本仓库实现 v3（`pi_terminal/src/modules/api/pi_module_api.h` 的
  `PI_MODULE_API_VERSION 3u`、`ModuleManager.cpp` 的 v3 校验）；示例模块可直接在本机加载，
  接真机仍要求目标机 aarch64 + Qt 6.5.3。

## 模块

| 目录名 | 中文名 | `manifest.id` | `module_id` | 形态 | 传输 | 目录 |
|---|---|---|---|---|---|---|
| `smart-planter` | 智能盆栽 · 环境看板 | `planter.environment` | 80 | 完整双端（ESP + 主机 + QML） | 固定 Pi 热点 LAN | `modules/smart-planter/`（固件 `esp/`） |
| `bed-sensor` | 床边守护 | `bed.guardian` | 84 | 完整双端（ESP + 主机 + QML） | BLE | `modules/bed-sensor/`（固件 `esp/`） |
| `blood-pressure` | 血压读数 | `health.pressure` | 83 | 仅主机（无 ESP 固件） | 固定 Pi 热点 LAN | `modules/blood-pressure/` |

## 演示工程

| 目录名 | 中文名 | `manifest.id` | `module_id` | 形态 | 说明 |
|---|---|---|---|---|---|
| `planter-fake` | 智能盆栽 · 演示看板 | `planter.fake` | 80 | 桌面演示（仅 x86_64） | 页面自己生成假数据，不接传感器；`module_id` 与真盆栽相同是故意的，不能用于实机部署 |

## 独立产品（不是模块包）

| 目录 | 产品 | `module_id` | 形态 | 说明 |
|---|---|---|---|---|
| `modules/xiaotian/` | 啸天红外护栏 | 81 | 标准插件包 | 已从独立面板迁成标准模块：`manifest.id` = `xiaotian.ir_fence`、`package_version 2.1.0`、`min_host_api: 3`，CMake 里 `add_subdirectory(../modules/xiaotian)`。迁移过程见 [`docs/xiaotian-standard-module-migration.md`](docs/xiaotian-standard-module-migration.md) |

## 不是模块

| 目录 | 角色 |
|---|---|
| `esp/bridge/S3_PiBridge_LinkIt_Host/` | 控制桥固件：LinkIt 模块通道、RC522 NFC、PBR1 上行 |
| `esp/shared/` | 模块与桥板共用的固件组件（data_service、device_https 等） |
| `modules/example/`、`modules/test_devices/` | 宿主自带的模块 SDK 测试桩，不对外发布 |
| `module-devkit/template/` | 新模块的最小完整工程，`module_devkit.py init` 的生成源 |

## 新增模块

1. `python3 module-devkit/module_devkit.py init <目录> --module-id <ID> --name "<中文名>"`
2. 在本表登记；`module_devkit.py validate <目录>` 与索引测试必须通过。
3. 若模块也有正式固件，放进同一个模块目录：`modules/<目录名>/esp/`（参照 `modules/smart-planter/esp/`）。
4. 独立产品放 `projects/<目录名>/`，并在“独立产品”区登记，不要伪装成模块包。
