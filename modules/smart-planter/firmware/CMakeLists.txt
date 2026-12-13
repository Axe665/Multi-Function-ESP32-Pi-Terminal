cmake_minimum_required(VERSION 3.16)
# module_firmware 形态：用 module-devkit 独立 SDK + 花盆私有组件构建。
#
# 为什么与上一级 esp/ 并存：那份工程（s3_pogo_device）把组件目录硬编码成
# esp/shared/*，而现场设备上跑的固件是从 module-devkit/sdk 取的 linkit_sdk
# （固件里的 __FILE__ 字符串可以证明这一点）。两种形态各留一份，互不覆盖。
set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(PLANTER_ESP "${CMAKE_CURRENT_LIST_DIR}/../esp")
set(EXTRA_COMPONENT_DIRS
    "${REPO_ROOT}/module-devkit/sdk/esp32/components"
    "${PLANTER_ESP}/components/lcd_st7789"
    "${PLANTER_ESP}/components/power_guard"
    "${PLANTER_ESP}/components/ui_env"
    "${REPO_ROOT}/esp/shared/pi_sensor_device"
    "${REPO_ROOT}/esp/shared/lvgl")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(module_firmware)
