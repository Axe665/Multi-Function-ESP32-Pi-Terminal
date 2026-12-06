# 红外护栏模块（module_id 81）主机插件。
#
# 与 module-devkit 的模块工程同构：manifest.json + 插件 .so + qml/ 页面。
# 差别只在数据面——这个模块的固件自带 HTTPS 服务，插件经宿主 network_request
# 代发（宿主按「模块自有设备」白名单放行），而不是走 PBR 的 BLE/LAN 数据帧。
#
# 构建产物直接 install 到 <libdir>/orange-pi-terminal/modules/xiaotian-81/，
# 由 ConnectionManager 在设备直连会话里当作预装包加载（不走联网下载与验签，
# 因为它随宿主一起发布，属于同一个信任边界）。

# manifest.json 原样嵌入 .so：ModuleManager 会比对 pi_module_manifest_json()
# 与安装目录里的 manifest.json 解析出的对象是否一致。
# 用 raw string 字面量而不是 -D 宏：JSON 里全是引号，宏定义要层层转义，
# 一有不慎就会把回车/反斜杠吃掉，变成「manifest 不一致」这种很难查的拒载。
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json" XIAOTIAN_MANIFEST_RAW)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/manifest_embedded.h"
"// 由 CMake 生成，勿手改\n#pragma once\nstatic const char XIAOTIAN_MANIFEST_JSON[] = R\"JSON(${XIAOTIAN_MANIFEST_RAW})JSON\";\n")

add_library(xiaotian_module SHARED src/module.cpp)
target_include_directories(xiaotian_module PRIVATE
    "${CMAKE_SOURCE_DIR}/src" "${CMAKE_CURRENT_BINARY_DIR}")
# 插件不链接 Qt：它跑在 worker 进程里，只需要 pi_module_api.h 这套纯 C ABI。
set_target_properties(xiaotian_module PROPERTIES
    OUTPUT_NAME "xiaotian_module"
    PREFIX "lib"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/package")

add_custom_command(TARGET xiaotian_module POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json"
            "${CMAKE_CURRENT_BINARY_DIR}/package/manifest.json"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/qml"
            "${CMAKE_CURRENT_BINARY_DIR}/package/qml"
    COMMENT "准备红外护栏插件包")

install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/package/"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/orange-pi-terminal/modules/xiaotian-81"
        COMPONENT TerminalRuntime)
