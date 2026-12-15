# 插件包内嵌：包由 module-devkit/tools/package_tool.py 签名生成后拷到 firmware/。
# 数据面与插件包都走标准链路 package_get/package_chunk（与花盆同一套）；
# 宿主生产构建不读取预装包，也不支持设备直连。
set(MODULE_EMBED_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
foreach(package_file embedded_package.json embedded_package.tar.zst)
    if(NOT EXISTS "${MODULE_EMBED_DIR}/${package_file}")
        message(FATAL_ERROR "Missing ${package_file}; run module-devkit/tools/package_tool.py build")
    endif()
endforeach()
idf_component_register(SRCS "node_main.c" "node_state.c" "pogo_service.c" INCLUDE_DIRS "."
    REQUIRES esp_driver_gpio esp_driver_uart esp_timer esp_wifi esp_event esp_netif
             nvs_flash esp_https_server mbedtls json bootloader_support linkit_sdk
             module_data_service lwip
    EMBED_FILES "${MODULE_EMBED_DIR}/embedded_package.json"
                "${MODULE_EMBED_DIR}/embedded_package.tar.zst")
