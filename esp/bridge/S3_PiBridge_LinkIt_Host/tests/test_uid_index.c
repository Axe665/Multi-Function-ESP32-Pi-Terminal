#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rfid_uid_index.h"

/* 与宿主 pi_terminal/tests/uid_index_test.cpp 同一组 KAT（key = 00..1f）。
 * 若桥板派生与宿主不一致，已绑定卡片会全部失配。 */
static const char *kKeyHex = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
static const char *kK4 = "27843c84cf800f24948bf9d127b2ed712c3183c9d059c88908ddfedba1bbc5c2";
static const char *kK7 = "83d0a599bd618acb71a7388521eabe689bd1c0db022753a5a94756249fd6c448";
static const char *kK10 = "da7fac89e131da427dc640e1be63d402f2a22bfd06bc3d81c12c082cf3a351cd";

static void decode_hex(const char *hex, uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        unsigned value = 0;
        assert(sscanf(hex + i * 2, "%2x", &value) == 1);
        out[i] = (uint8_t)value;
    }
}

static void check_vector(const uint8_t key[32], const uint8_t *uid, size_t uid_len,
                         const char *expected)
{
    uint8_t index[32];
    assert(rfid_uid_index(key, uid, uid_len, index));
    char hex[65];
    assert(rfid_uid_index_hex(index, hex));
    assert(strcmp(hex, expected) == 0);
    /* 小写 hex、固定 64 字符。 */
    assert(strlen(hex) == 64);
    for (size_t i = 0; i < 64; ++i)
        assert((hex[i] >= '0' && hex[i] <= '9') || (hex[i] >= 'a' && hex[i] <= 'f'));
}

int main(void)
{
    uint8_t key[32];
    decode_hex(kKeyHex, key, sizeof(key));

    const uint8_t uid4[4] = {0x01, 0x02, 0x03, 0x04};
    const uint8_t uid7[7] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
    const uint8_t uid10[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    check_vector(key, uid4, sizeof(uid4), kK4);
    check_vector(key, uid7, sizeof(uid7), kK7);
    check_vector(key, uid10, sizeof(uid10), kK10);

    /* 只接受 4/7/10 字节；其余长度失败关闭。 */
    uint8_t out[32];
    const size_t invalid[] = {0, 1, 3, 5, 6, 8, 9, 11, 16};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        uint8_t uid[16] = {0};
        assert(!rfid_uid_index(key, uid, invalid[i], out));
    }
    /* NULL 参数失败关闭。 */
    assert(!rfid_uid_index(NULL, uid4, sizeof(uid4), out));
    assert(!rfid_uid_index(key, NULL, sizeof(uid4), out));
    assert(!rfid_uid_index(key, uid4, sizeof(uid4), NULL));
    assert(!rfid_uid_index_hex(NULL, NULL));

    puts("PASS: bridge UID index matches host KAT (4/7/10-byte), invalid lengths fail closed");
    return 0;
}
