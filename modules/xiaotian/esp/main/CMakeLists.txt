# 插件包内嵌：包由 module-devkit/tools/package_tool.py 签名生成后拷到 firmware/。
# 数据面与插件包都走标准链路 package_get/package_chunk（与花盆同一套）；
# BLE-only 的 hotspot_lan 包通道由共享组件在 4581 上提供只读 HTTP。
# 宿主生产构建不读取预装包，也不支持设备直连。
# 构建脚本传入 PI_MODULE_PACKAGE_DIR（私有签名包目录）时优先使用它，
# 否则回退到工程根目录下跟踪的 embedded_package.*。
if(DEFINED PI_MODULE_PACKAGE_DIR AND NOT "${PI_MODULE_PACKAGE_DIR}" STREQUAL "")
    set(MODULE_EMBED_DIR "${PI_MODULE_PACKAGE_DIR}")
else()
    set(MODULE_EMBED_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
endif()
foreach(package_file embedded_package.json embedded_package.tar.zst)
    if(NOT EXISTS "${MODULE_EMBED_DIR}/${package_file}")
        message(FATAL_ERROR "Missing ${package_file}; run module-devkit/tools/package_tool.py build")
    endif()
endforeach()
# BT 依赖按 sdkconfig 条件化：LAN-only 不加 bt，BLE/双模才引入 NimBLE 组件。
# 共享组件同样只在 CONFIG_BT_ENABLED=y 时编译 BLE GATT 源码。
set(module_data_requires
    esp_driver_gpio esp_driver_uart esp_timer esp_wifi esp_event esp_netif
    nvs_flash mbedtls json bootloader_support linkit_sdk module_data_service module_transport_runtime lwip
)
if(CONFIG_BT_ENABLED)
    list(APPEND module_data_requires bt)
endif()
idf_component_register(SRCS "node_main.c" "node_state.c" "pogo_service.c" INCLUDE_DIRS "."
    REQUIRES ${module_data_requires}
    EMBED_FILES "${MODULE_EMBED_DIR}/embedded_package.json"
                "${MODULE_EMBED_DIR}/embedded_package.tar.zst")
