#include "module_data_ble_auth.h"

#include "mbedtls/md.h"

#include <stdio.h>
#include <string.h>

bool module_data_ble_auth_response(const uint8_t key[MODULE_DATA_BLE_AUTH_KEY_BYTES],
                                   const uint8_t challenge[MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES],
                                   uint8_t module_id, const char *boot_id,
                                   uint8_t out[MODULE_DATA_BLE_AUTH_FRAME_BYTES])
{
    if (!key || !challenge || !boot_id || !out) return false;
    if (strlen(boot_id) != 32) return false;
    char id[4];
    const int id_length = snprintf(id, sizeof(id), "%u", (unsigned)module_id);
    if (id_length <= 0 || id_length >= (int)sizeof(id)) return false;
    uint8_t message[MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES + 4U + 32U];
    memcpy(message, challenge, MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES);
    memcpy(message + MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES, id, (size_t)id_length);
    memcpy(message + MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES + id_length, boot_id, 32U);
    const size_t message_length =
        MODULE_DATA_BLE_AUTH_CHALLENGE_BYTES + (size_t)id_length + 32U;

    uint8_t mac[32];
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    const int result = info ? mbedtls_md_hmac(info, key, MODULE_DATA_BLE_AUTH_KEY_BYTES,
                                              message, message_length, mac)
                            : -1;
    memset(message, 0, sizeof(message));
    if (result != 0) {
        memset(mac, 0, sizeof(mac));
        return false;
    }
    out[0] = MODULE_DATA_BLE_AUTH_PREFIX;
    memcpy(out + 1, mac, sizeof(mac));
    memset(mac, 0, sizeof(mac));
    return true;
}
