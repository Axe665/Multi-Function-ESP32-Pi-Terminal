# 过时模块路径清单

本清单列出按要求保留、但不再属于当前模块实现的组件与文档。它们不得用于新模块，也不作为生产运行的依赖。当前标准参考实现是 [智能盆栽](../modules/smart-planter/README.md) 和 [红外护栏](../modules/xiaotian/esp/README.md)。

设备直连数据面（`esp/shared/module_device_https` 及其 SDK 副本）、宿主旧直连客户端/头文件和相关测试已删除，不再保留。下列条目只包括仍在使用的旧组件和仅作历史参考的文档。`modules/` 下的演示和测试模块不在本次标记范围内，不在这里列出，也不修改其源码。

## 保留但不支持的组件

| 路径 | 现状 | 为什么过时 |
|---|---|---|
| [esp/shared/module_control_service](../esp/shared/module_control_service/README.md) | 旧的模块控制面组件，源码保留 | 当前两个标准模块不使用它；仍有旧演示模块 [bed-sensor](../modules/bed-sensor/esp/main/main.c) 引用，该演示模块本身不在本清单的修改范围内 |
| [module-devkit/docs/DEVICE-DIRECT.md](../module-devkit/docs/DEVICE-DIRECT.md) | 设备直连模块的开发说明，文档保留 | 宿主已不支持该形态，组件和宿主接口均已删除 |
| [docs/DEVICE_PAGES.md](DEVICE_PAGES.md) | 设备直连模块的宿主侧说明，文档保留 | 描述的是已移除的宿主页面发现、配对路径和直连客户端 |

保留项的顶部都有过时说明。功能不恢复，保留的源码不进入新模块的构建依赖。

## 历史迁移记录

以下文档记录当时的迁移目标、取舍和实际部署状态，保留原文，只用于追溯：

- [啸天标准迁移方案](xiaotian-standard-module-migration.md)
- [啸天迁移进度 2026-12-05](xiaotian-migration-progress-2026-12-05.md)

文中关于 `preinstalled=true`、设备直连和 `DeviceDirectPolicy` 的描述都是历史状态。当前口径见 [模块包与安装模型](module-package-model.md)。
