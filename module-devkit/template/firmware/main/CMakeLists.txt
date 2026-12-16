set(MODULE_EMBED_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
foreach(package_file embedded_package.json embedded_package.tar.zst)
    if(NOT EXISTS "${MODULE_EMBED_DIR}/${package_file}")
        message(FATAL_ERROR "Missing ${package_file}; run module-devkit/firmware-build.sh or module_devkit.py prepare-firmware first")
    endif()
endforeach()
# 模板固件只依赖 SDK 自带的通用传输运行时、数据面、LinkIt 与板级引脚；
# 不再依赖已过时的旧控制面组件（演示模块 bed-sensor 仍保留旧依赖）。
idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES module_transport_runtime module_data_service linkit_sdk board_pins nvs_flash json mbedtls
    EMBED_FILES "${MODULE_EMBED_DIR}/embedded_package.json"
                "${MODULE_EMBED_DIR}/embedded_package.tar.zst")
