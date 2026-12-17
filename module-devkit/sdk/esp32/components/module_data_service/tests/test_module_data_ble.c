/* 固件 BLE 协议的离线单元测试（主机 gcc 编译，不依赖 ESP-IDF 目标）。
 * 覆盖：
 *   - module_data_ble.c 的 20 字节分片/重组/CRC32（与 BleTransport 对端格式一致）
 *   - module_data_ble_auth.c 的 0xB1 挑战响应公式（与宿主 BleTransport 一致）
 * 运行：bash esp/shared/module_data_service/tests/run_host_tests.sh
 */
#include "module_data_ble.h"
#include "module_data_ble_auth.h"

#include <openssl/hmac.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t frames[600][MODULE_DATA_BLE_FRAME_SIZE];
    size_t lengths[600];
    size_t count;
} frame_sink_t;

static bool collect(const uint8_t *frame, size_t length, void *context)
{
    frame_sink_t *sink = (frame_sink_t *)context;
    if (sink->count >= sizeof(sink->frames) / sizeof(sink->frames[0])) return false;
    assert(length <= MODULE_DATA_BLE_FRAME_SIZE);
    memcpy(sink->frames[sink->count], frame, length);
    sink->lengths[sink->count] = length;
    ++sink->count;
    return true;
}

static void test_fragmentation_and_reassembly(void)
{
    const size_t sizes[] = {0, 1, 13, 14, 15, 100, 512, 1000};
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); ++s) {
        const size_t size = sizes[s];
        uint8_t *payload = size ? malloc(size) : NULL;
        for (size_t i = 0; i < size; ++i) payload[i] = (uint8_t)(i * 37u + 11u);
        frame_sink_t sink = {0};
        assert(module_data_ble_encode((uint16_t)(s + 7), payload, size, collect, &sink));
        const size_t expected_fragments = (size + 4u + MODULE_DATA_BLE_MTU_PAYLOAD - 1u) /
                                          MODULE_DATA_BLE_MTU_PAYLOAD;
        assert(sink.count == expected_fragments);
        module_data_ble_reassembler_t reassembler;
        module_data_ble_reassembler_reset(&reassembler);
        const uint8_t *out = NULL;
        size_t out_length = 1;
        for (size_t i = 0; i < sink.count; ++i) {
            const bool complete = module_data_ble_reassembler_push(&reassembler, sink.frames[i],
                                                                   sink.lengths[i], &out, &out_length);
            assert(complete == (i + 1 == sink.count));
            if (complete) {
                assert(out_length == size);
                if (size) assert(memcmp(out, payload, size) == 0);
            }
        }
        free(payload);
    }
    printf("ok fragmentation_and_reassembly\n");
}

static void test_crc_and_order_rejection(void)
{
    uint8_t payload[100];
    for (size_t i = 0; i < sizeof(payload); ++i) payload[i] = (uint8_t)i;
    frame_sink_t sink = {0};
    assert(module_data_ble_encode(1, payload, sizeof(payload), collect, &sink));
    assert(sink.count > 1);

    module_data_ble_reassembler_t reassembler;
    const uint8_t *out = NULL;
    size_t out_length = 0;
    /* 乱序：直接从第二片开始应被拒绝。 */
    module_data_ble_reassembler_reset(&reassembler);
    assert(!module_data_ble_reassembler_push(&reassembler, sink.frames[1], sink.lengths[1],
                                             &out, &out_length));
    /* CRC 破坏：翻转最后一片中的一个载荷字节。 */
    module_data_ble_reassembler_reset(&reassembler);
    uint8_t corrupted[MODULE_DATA_BLE_FRAME_SIZE];
    const size_t last = sink.count - 1;
    memcpy(corrupted, sink.frames[last], sink.lengths[last]);
    corrupted[sink.lengths[last] - 1] ^= 0x01;
    for (size_t i = 0; i < sink.count; ++i) {
        const uint8_t *frame = i == last ? corrupted : sink.frames[i];
        const bool complete = module_data_ble_reassembler_push(&reassembler, frame,
                                                               sink.lengths[i], &out, &out_length);
        if (i + 1 == sink.count) assert(!complete);
        else assert(!complete);
    }
    /* 20 字节以上的片段必须拒绝。 */
    uint8_t oversized[21] = {0};
    assert(!module_data_ble_decode(oversized, sizeof(oversized), NULL));
    uint8_t short_frame[5] = {0};
    module_data_ble_fragment_t decoded;
    assert(!module_data_ble_decode(short_frame, sizeof(short_frame), &decoded));
    printf("ok crc_and_order_rejection\n");
}

static void fill(uint8_t *data, size_t length, uint8_t seed)
{
    for (size_t i = 0; i < length; ++i) data[i] = (uint8_t)(seed + i * 13u);
}

static void test_authentication_formula(void)
{
    uint8_t key[32], challenge[32], out[33];
    fill(key, sizeof(key), 0x11);
    fill(challenge, sizeof(challenge), 0x77);
    const char *boot = "0123456789abcdef0123456789abcdef";
    const uint8_t ids[] = {0, 1, 80, 81, 255};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        assert(module_data_ble_auth_response(key, challenge, ids[i], boot, out));
        assert(out[0] == 0xB1);
        char id[8];
        const int id_length = snprintf(id, sizeof(id), "%u", (unsigned)ids[i]);
        uint8_t message[32 + 8 + 32];
        memcpy(message, challenge, 32);
        memcpy(message + 32, id, (size_t)id_length);
        memcpy(message + 32 + id_length, boot, 32);
        unsigned char expected[EVP_MAX_MD_SIZE];
        unsigned expected_length = 0;
        assert(HMAC(EVP_sha256(), key, sizeof(key), message,
                    (size_t)(32 + id_length + 32), expected, &expected_length) != NULL);
        assert(expected_length == 32);
        assert(memcmp(out + 1, expected, 32) == 0);
    }
    /* boot_id 长度必须为 32，否则拒绝（协议身份固定长度）。 */
    assert(!module_data_ble_auth_response(key, challenge, 80, "short", out));
    assert(!module_data_ble_auth_response(key, challenge, 80, NULL, out));
    /* 密钥/挑战任何变化都会改变输出。 */
    uint8_t original[33], out2[33];
    assert(module_data_ble_auth_response(key, challenge, 80, boot, original));
    key[0] ^= 0x01;
    assert(module_data_ble_auth_response(key, challenge, 80, boot, out2));
    assert(memcmp(original + 1, out2 + 1, 32) != 0);
    key[0] ^= 0x01;
    challenge[0] ^= 0x01;
    assert(module_data_ble_auth_response(key, challenge, 80, boot, out2));
    assert(memcmp(original + 1, out2 + 1, 32) != 0);
    printf("ok authentication_formula\n");
}

int main(void)
{
    test_fragmentation_and_reassembly();
    test_crc_and_order_rejection();
    test_authentication_formula();
    printf("module_data_ble host tests passed\n");
    return 0;
}
