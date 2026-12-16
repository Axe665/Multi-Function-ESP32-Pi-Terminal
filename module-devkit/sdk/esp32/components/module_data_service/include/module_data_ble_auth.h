#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MODULE_DATA_BLE_AUTH_PREFIX 0xB1u
#define MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES 32u
#define MODULE_DATA_BLE_AUTH_KEY_BYTES 32u
#define MODULE_DATA_BLE_AUTH_FRAME_BYTES 33u

/* BLE 应用层挑战-响应（F-REVIEW-2 §D2，docs/design/module-ble-transport.md §3）：
 *   out[0]   = 0xB1
 *   out[1..] = HMAC-SHA256(key, challenge ‖ module_id 十进制 ASCII ‖ boot_id ASCII)
 * module_id 为无前导零十进制；boot_id 为 32 位小写十六进制字符串。
 * 与 pi_terminal/src/transport/BleTransport.cpp 的 hmacResponse() 逐字节一致。
 * 密钥内容不打印、不落日志。 */
bool module_data_ble_auth_response(const uint8_t key[MODULE_DATA_BLE_AUTH_KEY_BYTES],
                                   const uint8_t challenge[MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES],
                                   uint8_t module_id, const char *boot_id,
                                   uint8_t out[MODULE_DATA_BLE_AUTH_FRAME_BYTES]);

#ifdef __cplusplus
}
#endif
