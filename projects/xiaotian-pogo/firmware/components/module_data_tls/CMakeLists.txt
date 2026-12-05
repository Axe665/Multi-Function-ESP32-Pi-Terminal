idf_component_register(
    SRCS "module_data_tls.c"
    INCLUDE_DIRS "include"
    REQUIRES mbedtls
    PRIV_REQUIRES lwip esp_timer
)
