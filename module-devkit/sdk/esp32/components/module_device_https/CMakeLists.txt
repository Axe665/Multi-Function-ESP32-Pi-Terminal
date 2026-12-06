# 设备直连数据面：模块自建 HTTPS 服务，Pi 侧用证书指纹钉扎 + token 拉数据。
# 与 module_data_service（裸 TCP）的区别见 include/module_device_https.h 的说明。
idf_component_register(
    SRCS "module_device_https.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_https_server mbedtls json nvs_flash esp_timer)
