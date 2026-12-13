set(PLANTER_MAIN "${CMAKE_CURRENT_LIST_DIR}/../../esp/main")
idf_component_register(
    SRCS "${PLANTER_MAIN}/main.c"
    INCLUDE_DIRS "." "${PLANTER_MAIN}"
    REQUIRES linkit_sdk board_pins nvs_flash esp_driver_gpio module_data_service pi_sensor_device json mbedtls lcd_st7789 ui_env lvgl power_guard
    EMBED_FILES "${CMAKE_CURRENT_LIST_DIR}/embedded_package.json" "${CMAKE_CURRENT_LIST_DIR}/embedded_package.tar.zst")
