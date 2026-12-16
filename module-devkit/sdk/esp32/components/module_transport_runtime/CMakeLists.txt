# 通用模块传输运行时：LinkIt 控制面、module-transport-v1 上报、
# module_data_service 生命周期、BLE-only 配对入口、WiFi/热点包 HTTP 编排。
# 不包含任何产品专有业务；模块通过回调提供业务命令与 WiFi 配网策略。
idf_component_register(
    SRCS
        "module_transport_runtime.c"
        "module_transport_mode.c"
        "module_transport_report.c"
        "module_transport_identity.c"
        "module_transport_package.c"
    INCLUDE_DIRS "include"
    REQUIRES module_data_service
    PRIV_REQUIRES
        linkit_sdk
        json
        mbedtls
        nvs_flash
        esp_hw_support
        esp_netif
        esp_event
        esp_driver_gpio
        freertos
)
