# 内嵌签名包放在工程根（与 module-devkit/template 的约定一致），
# 由 module-devkit/firmware-build.sh 或 module_devkit.py prepare-firmware 复制进来。
set(XT_EMBED_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
foreach(package_file embedded_package.json embedded_package.tar.zst)
    if(NOT EXISTS "${XT_EMBED_DIR}/${package_file}")
        message(FATAL_ERROR "缺少 ${package_file}：先跑 module_devkit.py prepare-firmware，或用 firmware-build.sh 构建")
    endif()
endforeach()

idf_component_register(
    SRCS "main.c" "node_state.c"
    INCLUDE_DIRS "."
    REQUIRES linkit_sdk board_pins module_control_service module_data_service
             nvs_flash esp_netif esp_wifi esp_event esp_driver_gpio esp_timer
             json mbedtls
    PRIV_REQUIRES esp_driver_uart
    EMBED_FILES "${XT_EMBED_DIR}/embedded_package.json" "${XT_EMBED_DIR}/embedded_package.tar.zst")
