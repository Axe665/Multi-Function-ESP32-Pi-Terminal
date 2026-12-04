idf_component_register(
    SRCS "module_data_service.c" "module_data_tls.c" "module_data_ble.c" "module_data_ble_gatt.c" "module_data_wifi.c" "module_data_package.c" "module_data_http_package.c" "module_data_mdns.c"
    INCLUDE_DIRS "include"
    REQUIRES json freertos
    # mdns = ESP-IDF 官方 mDNS 组件（组件名 mdns，头文件 mdns.h）。ESP-IDF 5.x
    # 主仓不自带，工程需通过 idf_component.yml 声明 espressif/mdns 或预置
    # managed_components。缺它时编译会直接失败（不允许静默不广播）。
    PRIV_REQUIRES lwip mbedtls esp_wifi esp_netif esp_event esp_timer nvs_flash bt esp_http_server mdns
)
