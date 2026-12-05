cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "2.1.0")
# 共享模块数据面组件（与花盆同一套）：TLS 数据面、package_get/package_chunk、
# BLE 分包、mDNS。组件目录在仓库 sdk/esp-firmware/esp/shared 下。
list(APPEND EXTRA_COMPONENT_DIRS
     "${CMAKE_CURRENT_LIST_DIR}/../../../sdk/esp-firmware/esp/shared")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(xiaotian_io4_probe)
