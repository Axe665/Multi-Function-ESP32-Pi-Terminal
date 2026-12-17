#include "rfid_uid_index.h"

#include <string.h>

#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

// 域分隔标签。改这个字符串等于换一套索引，必须同时改宿主 uid_index.cpp。
static const char kDomainLabel[] = "p0-rfid-index-v1";

bool rfid_uid_index(const uint8_t key[32], const uint8_t *uid, size_t uid_len,
                    uint8_t out[32])
{
    if (!key || !uid || !out) return false;
    if (uid_len != 4 && uid_len != 7 && uid_len != 10) return false;
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md) return false;

    uint8_t message[sizeof(kDomainLabel) - 1 + 1 + 10];
    size_t used = 0;
    memcpy(message, kDomainLabel, sizeof(kDomainLabel) - 1);
    used += sizeof(kDomainLabel) - 1;
    message[used++] = (uint8_t)uid_len;
    memcpy(message + used, uid, uid_len);
    used += uid_len;

    const int rc = mbedtls_md_hmac(md, key, 32, message, used, out);
    // 消息里含原始 UID；算完立刻清掉栈上副本。
    mbedtls_platform_zeroize(message, sizeof(message));
    return rc == 0;
}

bool rfid_uid_index_hex(const uint8_t index[32], char out[65])
{
    static const char kDigits[] = "0123456789abcdef";
    if (!index || !out) return false;
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kDigits[index[i] >> 4];
        out[i * 2 + 1] = kDigits[index[i] & 0x0f];
    }
    out[64] = '\0';
    return true;
}
