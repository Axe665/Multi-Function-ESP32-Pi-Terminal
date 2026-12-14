cmake_minimum_required(VERSION 3.16)

# 组件来自 module-devkit 的独立 SDK；与花盆一致，不依赖 MODULE_SDK_DIR 环境变量，
# 直接用仓库相对路径，环境变量存在时优先（firmware-build.sh 会设）。
set(XT_ROOT "${CMAKE_CURRENT_LIST_DIR}")
if(DEFINED ENV{MODULE_SDK_DIR})
    set(MODULE_SDK_DIR "$ENV{MODULE_SDK_DIR}")
else()
    set(MODULE_SDK_DIR "${XT_ROOT}/../../../module-devkit/sdk")
endif()
set(EXTRA_COMPONENT_DIRS "${MODULE_SDK_DIR}/esp32/components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# 显式版本号写进 esp_app_desc：不设的话是 git describe（含 -dirty），
# 现场无法区分“哪个是发布镜像”。ESP-IDF 5.5 读的是 PROJECT_VERSION。
project(xiaotian_ir_fence VERSION 3.0.0)
