# 模块包与安装模型

本文是当前模块包分发、安装和验收的唯一口径。新模块、宿主改动、工具链文档和评审都以本文为准。

当前生产只有一条路径：模块固件内嵌签名包，Pi 通过 `package_get` 下载，验签后安装。参考实现是智能盆栽（module 80）和红外护栏（module 81）。设备直连、宿主预装包、没有内嵌签名包的老固件兼容都不在生产实现中。

## 生产路径

1. 模块工程由 `module-devkit` 或等价工具构建 host 插件、`manifest.json` 和 QML，再用 [package_tool.py](../module-devkit/tools/package_tool.py) 生成带 Ed25519 签名的 `package.json` 与 `package.tar.zst`。
2. 模块固件把签名包内嵌为 `embedded_package.json` 和 `embedded_package.tar.zst`，并实现 `package_get` / `package_chunk`。花盆和啸天的固件包输入分别是 [花盆 CMakeLists](../modules/smart-planter/esp/main/CMakeLists.txt) 和 [啸天 CMakeLists](../modules/xiaotian/esp/main/CMakeLists.txt)。
3. Pi 收到 `package_get` 响应后，由 `package_tool.py` 校验签名、包摘要、文件摘要、`module_id`、ABI、目标架构、Qt 主版本和入口文件，再按包摘要安装到模块目录。
4. 宿主加载 host 插件和 QML 页面。标准模块的页面来自签名包，不来自宿主安装目录里的预装副本。

宿主安装与校验入口在 [ConnectionManager.cpp](../pi_terminal/src/core/ConnectionManager.cpp)。签名私钥只存在于发布环境，不入库、不进固件。

## 生产不支持的路径

以下路径已经从生产实现移除，不得用于新模块，也不作为排障时的回退方案：

- 设备直连模块：宿主不再支持通过 `business_adapter` 和 `https_port` 绕过标准传输策略；桥板也不再解析或转发这两个字段。旧设备必须改为标准 `module-transport-v1` 字段，不能把这两个字段当作可用入口。
- 宿主预装包：生产构建不编译 `profile.preinstalled` 快捷路径，也不支持把模块包安装到宿主模块目录作为交付方式。旧 `product.json` 中残留的 `preinstalled=true` 会被忽略，并记录警告。
- 没有内嵌签名包的老模块固件：不再走“从宿主本地包短路”的兼容路径。模块固件必须先具备签名包和 `package_get` 能力。
- 设备直连的旧页面目录和配对文件：宿主不再扫描 `pages/<目录>/channel.json`，不再读取 `xiaotian-device.json`。

`modules/xiaotian/CMakeLists.txt` 仍构建 host 插件包，但不再执行安装动作。它的产物用于签名打包和本地测试，不是交付路径。

旧组件和旧文档的保留位置见 [旧模块路径清单](legacy-module-paths.md)。那些文件只做历史保留，不算当前实现。

## 测试与离线演示专用预装

生产源码保留一个编译期开关，供离线演示和本地测试使用：

```sh
./build_scripts/build_terminal.sh --test-preinstalled
```

该命令使用 `pi_terminal/build-test-preinstalled` 目录，并给 CMake 传入 `-DORANGE_PI_TEST_PREINSTALLED=ON`。只有这个测试构建会编译预装包路径，允许按 `profile.preinstalled=true` 从宿主模块目录加载包。默认构建不编译该路径；生产发布不得传入这个参数。

测试构建配合桌面演示时使用：

```sh
python3 pi_terminal/tools/desktop_demo.py --build pi_terminal/build-test-preinstalled
```

`pi_terminal/tools/desktop_demo.py` 中 module 201 的 `preinstalled=True` 只服务演示和离线测试。使用生产构建启动时，该字段被忽略，走标准包路径。测试构建也不能作为新模块的交付依据，模块的 manifest 里没有 `preinstalled` 字段。

## 新模块检查清单

- host 插件、`manifest.json` 和 QML 按标准模块包组织，参考 [花盆 manifest](../modules/smart-planter/manifest.json) 和 [啸天 manifest](../modules/xiaotian/manifest.json)。
- 固件内嵌签名包，并提供 `package_get` / `package_chunk`。
- 不新增设备直连字段，不依赖 `preinstalled`，不依赖宿主内置页面目录。
- 生产构建必须保持 `ORANGE_PI_TEST_PREINSTALLED=OFF`。
- 签名私钥不进入仓库、固件、CI 日志或模块产物。

## 相关文档

- 工具链与 SDK 入口：[module-devkit README](../module-devkit/README.md)（含 `quickstart` 无 Pi 全流程、`package-sign`/`verify`/`mock` 与四模式固件；模板固件使用 `module_transport_runtime` 与 `module_data_service`，不使用过时的 `module_control_service`）。
- 旧组件清单：[legacy-module-paths.md](legacy-module-paths.md)。早期迁移记录已移出当前文档树，需要追溯时从 git 历史查。
- 真机验收清单：[PHYSICAL-PI-TEST.md](../module-devkit/docs/PHYSICAL-PI-TEST.md)。
