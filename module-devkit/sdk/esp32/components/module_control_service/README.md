# module_control_service：旧模块控制面

> **过时组件，仅历史保留。** 宿主的设备直连路径已移除，当前花盆或啸天模块不使用本组件。只有旧演示模块 `modules/bed-sensor` 仍在引用它。不要在新模块中引用，维护入口见仓库根目录 `docs/legacy-module-paths.md`。

本组件安装 LinkIt 设备角色，配置模块 DET，并启动握手、配置和心跳任务。它不承载应用数据负载。
