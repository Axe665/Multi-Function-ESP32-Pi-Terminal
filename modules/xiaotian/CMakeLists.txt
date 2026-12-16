# 红外护栏模块（module_id 81）主机插件。
#
# 与 module-devkit 的模块工程同构：manifest.json + 插件 .so + qml/ 页面。
# 数据面走标准 LAN 业务通道：宿主推送 status，插件通过 send_data 下发命令。
# 设备直连和宿主预装包路径已移除。
#
# 构建产物用于签名打包和本地测试，不再安装到宿主模块目录作为预装包。
# 生产交付由 modules/xiaotian/esp 内嵌签名包，经 package_get 下载并验签。

cmake_minimum_required(VERSION 3.16)

# 单独构建（module-devkit build/package-sign）时作为顶层工程；
# 被 pi_terminal 通过 add_subdirectory 引入时沿用父工程配置，不重复 project()。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(xiaotian_module LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

# manifest.json 原样嵌入 .so：ModuleManager 会比对 pi_module_manifest_json()
# 与安装目录里的 manifest.json 解析出的对象是否一致。
# 用 raw string 字面量而不是 -D 宏：JSON 里全是引号，宏定义要层层转义，
# 一有不慎就会把回车/反斜杠吃掉，变成「manifest 不一致」这种很难查的拒载。
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json" XIAOTIAN_MANIFEST_RAW)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/manifest_embedded.h"
"// 由 CMake 生成，勿手改\n#pragma once\nstatic const char XIAOTIAN_MANIFEST_JSON[] = R\"JSON(${XIAOTIAN_MANIFEST_RAW})JSON\";\n")

get_filename_component(_XIAOTIAN_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

add_library(xiaotian_module SHARED src/module.cpp)
target_include_directories(xiaotian_module PRIVATE
    "${_XIAOTIAN_REPO_ROOT}/pi_terminal/src" "${CMAKE_CURRENT_BINARY_DIR}")
# 插件不链接 Qt：它跑在 worker 进程里，只需要 pi_module_api.h 这套纯 C ABI。
set_target_properties(xiaotian_module PROPERTIES
    OUTPUT_NAME "xiaotian_module"
    PREFIX "lib"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/package")

add_custom_command(TARGET xiaotian_module POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:xiaotian_module>"
            "${CMAKE_CURRENT_BINARY_DIR}/libxiaotian_module.so"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json"
            "${CMAKE_CURRENT_BINARY_DIR}/package/manifest.json"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/qml"
            "${CMAKE_CURRENT_BINARY_DIR}/package/qml"
    COMMENT "准备红外护栏插件包")
