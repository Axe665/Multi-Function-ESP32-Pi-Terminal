#pragma once

// 仅给 tests/run_host_tests.py 的 HMAC KAT 主机编译使用：只启用 MD +
// SHA-256，避免为了一个向量测试编译整棵 MbedTLS。固件构建使用 ESP-IDF 的
// mbedtls 配置（sdkconfig），不受本文件影响。
#define MBEDTLS_CONFIG_VERSION 0x03060000
#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_PLATFORM_NO_STD_FUNCTIONS
#define MBEDTLS_PLATFORM_STD_MEM_HDR <stdlib.h>
#define MBEDTLS_PLATFORM_CALLOC_MACRO calloc
#define MBEDTLS_PLATFORM_FREE_MACRO free
