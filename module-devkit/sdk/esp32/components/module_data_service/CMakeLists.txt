set(module_data_sources
    "module_data_service.c"
    "module_data_tls.c"
    "module_data_wifi.c"
    "module_data_package.c"
    "module_data_http_package.c"
    "module_data_mdns.c"
)
# 注意：PRIV_REQUIRES 在 IDF 的“组件依赖预展开”阶段求值，此时 sdkconfig 的
# CONFIG_* 还不可用，所以 bt 必须无条件列入依赖；是否编译 BLE 源码由下面的
# CONFIG_BT_ENABLED 决定。CONFIG_BT_ENABLED=n 时 bt 组件本身不产生任何 BLE
# 代码，LAN-only 镜像里不会出现 NimBLE/BLE 符号。
set(module_data_private_requires
    lwip mbedtls esp_wifi esp_netif esp_event esp_timer nvs_flash esp_http_server mdns bt
)
# LAN-only 固件（CONFIG_BT_ENABLED=n）不编译任何 NimBLE 源码：
# BLE 代码全部从镜像中剔除，而不是运行时关闭。BLE-only 与双模固件保留。
if(CONFIG_BT_ENABLED)
    list(APPEND module_data_sources "module_data_ble.c" "module_data_ble_gatt.c" "module_data_ble_auth.c")
endif()
idf_component_register(
    SRCS ${module_data_sources}
    INCLUDE_DIRS "include"
    REQUIRES json freertos
    PRIV_REQUIRES ${module_data_private_requires}
)
