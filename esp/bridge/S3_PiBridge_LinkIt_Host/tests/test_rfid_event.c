#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "rfid_event.h"
#include "rfid_service.h"

static void test_card_event(void)
{
    const char *index = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char json[256];
    assert(rfid_card_event_json("front-reader", index, 12345, json, sizeof(json)));
    assert(strstr(json, "\"event\":\"rfid_card\"") != NULL);
    assert(strstr(json, "\"reader_id\":\"front-reader\"") != NULL);
    assert(strstr(json, "\"uid_index\":\"") != NULL);
    assert(strstr(json, index) != NULL);
    /* 事件里不得出现旧原始 UID 字段。 */
    assert(strstr(json, "\"uid\"") == NULL);
    assert(strstr(json, "uid_len") == NULL);
    /* 只接受 64 位小写 hex 索引，且 reader_id 不能注入 JSON。 */
    assert(!rfid_card_event_json("front-reader", "A1B2C3D4", 1, json, sizeof(json)));
    assert(!rfid_card_event_json("front-reader", index, -1, json, sizeof(json)));
    assert(!rfid_card_event_json("bad\"reader", index, 1, json, sizeof(json)));
    assert(!rfid_card_event_json("front-reader", index, 1, json, 16));

    printf("PASS: card event carries only uid_index (64 lowercase hex), no raw UID fields\n");
}

static void test_status_event(void)
{
    rfid_status_t status = {
        .enabled = true,
        .online = true,
        .version = 146,
        .reports = 9,
        .read_errors = 8,
        .tx_failures = 1,
        .last_error = 0,
        .key_ready = true,
    };
    char json[256];
    assert(rfid_status_event_json("front-reader", &status, json, sizeof(json)));
    assert(strstr(json, "\"event\":\"rfid_status\"") != NULL);
    assert(strstr(json, "\"enabled\":true") != NULL);
    assert(strstr(json, "\"online\":true") != NULL);
    assert(strstr(json, "\"version\":146") != NULL);
    assert(strstr(json, "\"reports\":9") != NULL);
    assert(strstr(json, "\"read_errors\":8") != NULL);
    assert(strstr(json, "\"tx_failures\":1") != NULL);
    assert(strstr(json, "\"last_error\":0") != NULL);
    assert(strstr(json, "\"key_ready\":true") != NULL);
    /* 状态字段不能包含原始 UID 或索引。 */
    assert(strstr(json, "\"uid\"") == NULL);
    assert(strstr(json, "uid_len") == NULL);
    assert(strstr(json, "uid_index") == NULL);
    status.key_ready = false;
    assert(rfid_status_event_json("front-reader", &status, json, sizeof(json)));
    assert(strstr(json, "\"key_ready\":false") != NULL);

    printf("PASS: status event carries reader telemetry incl. key_ready, no UID fields\n");
}

int main(void)
{
    test_card_event();
    test_status_event();
    return 0;
}
