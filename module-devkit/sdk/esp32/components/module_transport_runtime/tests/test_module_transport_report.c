#include "module_transport_report.h"

#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)

static const char *const kPin =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static const char *const kBoot = "00112233445566778899aabbccddeeff";

static cJSON *build(const module_transport_report_t *report, char *buffer, size_t capacity,
                    size_t *length)
{
    *length = module_transport_report_build(report, buffer, capacity);
    CHECK(*length > 0);
    CHECK(strlen(buffer) == *length);
    cJSON *json = cJSON_Parse(buffer);
    CHECK(json != NULL);
    return json;
}

static void field_string(const cJSON *json, const char *name, const char *expected)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, name);
    CHECK(cJSON_IsString(item));
    CHECK(strcmp(item->valuestring, expected) == 0);
}

static void field_absent(const cJSON *json, const char *name)
{
    CHECK(cJSON_GetObjectItemCaseSensitive(json, name) == NULL);
}

static void check_modes(void)
{
    CHECK(strcmp(module_transport_mode_name(MODULE_TRANSPORT_MODE_FIXED_HOTSPOT_LAN),
                 "fixed_hotspot_lan") == 0);
    CHECK(strcmp(module_transport_mode_name(MODULE_TRANSPORT_MODE_FIXED_BLE),
                 "fixed_ble") == 0);
    CHECK(strcmp(module_transport_mode_name(MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST),
                 "dual_ble_first") == 0);
    CHECK(strcmp(module_transport_mode_name(MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST),
                 "dual_lan_first") == 0);
    CHECK(module_transport_mode_name((module_transport_mode_t)99) == NULL);
    CHECK(module_transport_mode_has_lan(MODULE_TRANSPORT_MODE_FIXED_HOTSPOT_LAN));
    CHECK(!module_transport_mode_has_ble(MODULE_TRANSPORT_MODE_FIXED_HOTSPOT_LAN));
    CHECK(module_transport_mode_is_ble_only(MODULE_TRANSPORT_MODE_FIXED_BLE));
    CHECK(module_transport_mode_has_ble(MODULE_TRANSPORT_MODE_FIXED_BLE));
    CHECK(!module_transport_mode_has_lan(MODULE_TRANSPORT_MODE_FIXED_BLE));
    CHECK(module_transport_mode_has_lan(MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST) &&
          module_transport_mode_has_ble(MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST) &&
          !module_transport_mode_is_ble_only(MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST));
    CHECK(module_transport_mode_has_lan(MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST) &&
          module_transport_mode_has_ble(MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST) &&
          !module_transport_mode_is_ble_only(MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST));
    CHECK(strcmp(module_transport_package_name(MODULE_TRANSPORT_PACKAGE_DATA), "data") == 0);
    CHECK(strcmp(module_transport_package_name(MODULE_TRANSPORT_PACKAGE_HOTSPOT_LAN),
                 "hotspot_lan") == 0);
    CHECK(module_transport_package_name((module_transport_package_t)99) == NULL);
}

static void check_report_variants(void)
{
    char buffer[768];
    size_t length = 0;

    module_transport_report_t lan = {
        .transport_mode = "fixed_hotspot_lan",
        .package_transport = "data",
        .module_instance = "env-01",
        .pin_sha256 = kPin,
        .include_boot_id = false,
        .include_ble = false,
        .lan_address = "10.0.0.2",
        .lan_port = 4580,
    };
    cJSON *json = build(&lan, buffer, sizeof(buffer), &length);
    field_string(json, "schema", "module-transport-v1");
    field_string(json, "transport_mode", "fixed_hotspot_lan");
    field_string(json, "package_transport", "data");
    field_string(json, "module_instance", "env-01");
    field_string(json, "pin_sha256", kPin);
    field_string(json, "lan_address", "10.0.0.2");
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(json, "lan_port");
    CHECK(cJSON_IsNumber(port) && port->valuedouble == 4580);
    field_absent(json, "boot_id");
    field_absent(json, "ble_name");
    field_absent(json, "ble_address");
    field_absent(json, "ble_key_ready");
    cJSON_Delete(json);

    module_transport_report_t lan_no_address = lan;
    lan_no_address.lan_address = NULL;
    json = build(&lan_no_address, buffer, sizeof(buffer), &length);
    field_absent(json, "lan_address");
    field_absent(json, "lan_port");
    cJSON_Delete(json);

    /* 历史兼容：LAN-only 也可以上报 boot_id。 */
    module_transport_report_t lan_boot = lan;
    lan_boot.include_boot_id = true;
    lan_boot.boot_id = kBoot;
    json = build(&lan_boot, buffer, sizeof(buffer), &length);
    field_string(json, "boot_id", kBoot);
    field_absent(json, "ble_name");
    cJSON_Delete(json);

    module_transport_report_t ble = {
        .transport_mode = "fixed_ble",
        .package_transport = "hotspot_lan",
        .module_instance = "ir-01",
        .pin_sha256 = kPin,
        .include_boot_id = true,
        .boot_id = kBoot,
        .include_ble = true,
        .ble_name = "IR_81",
        .ble_address = "aa:bb:cc:dd:ee:ff",
        .ble_key_ready = true,
        .lan_address = "10.0.0.3",
        .lan_port = 4580,
    };
    json = build(&ble, buffer, sizeof(buffer), &length);
    field_string(json, "transport_mode", "fixed_ble");
    field_string(json, "package_transport", "hotspot_lan");
    field_string(json, "boot_id", kBoot);
    field_string(json, "ble_name", "IR_81");
    field_string(json, "ble_address", "aa:bb:cc:dd:ee:ff");
    const cJSON *ready = cJSON_GetObjectItemCaseSensitive(json, "ble_key_ready");
    CHECK(cJSON_IsBool(ready) && cJSON_IsTrue(ready));
    field_string(json, "lan_address", "10.0.0.3");
    cJSON_Delete(json);

    /* MAC 读取失败时省略 ble_address，其余 BLE 字段保留。 */
    module_transport_report_t ble_no_address = ble;
    ble_no_address.ble_address = NULL;
    ble_no_address.ble_key_ready = false;
    json = build(&ble_no_address, buffer, sizeof(buffer), &length);
    field_absent(json, "ble_address");
    ready = cJSON_GetObjectItemCaseSensitive(json, "ble_key_ready");
    CHECK(cJSON_IsBool(ready) && cJSON_IsFalse(ready));
    cJSON_Delete(json);

    module_transport_report_t dual = ble;
    dual.transport_mode = "dual_lan_first";
    dual.package_transport = "data";
    json = build(&dual, buffer, sizeof(buffer), &length);
    field_string(json, "transport_mode", "dual_lan_first");
    field_string(json, "package_transport", "data");
    cJSON_Delete(json);
}

static void check_invalid_inputs(void)
{
    char buffer[768];
    module_transport_report_t report = {
        .transport_mode = "fixed_ble",
        .package_transport = "data",
        .module_instance = "ir-01",
        .pin_sha256 = kPin,
        .include_boot_id = true,
        .boot_id = kBoot,
        .include_ble = true,
        .ble_name = "IR_81",
    };
    CHECK(module_transport_report_build(NULL, buffer, sizeof(buffer)) == 0);
    CHECK(module_transport_report_build(&report, NULL, sizeof(buffer)) == 0);
    CHECK(module_transport_report_build(&report, buffer, 0) == 0);

    module_transport_report_t bad = report;
    bad.transport_mode = "fixed_both";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.package_transport = "https";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.module_instance = "";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.pin_sha256 = "abcd";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.pin_sha256 = "ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef0123456789";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.boot_id = "short";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.ble_name = "";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.ble_address = "AA:BB:CC:DD:EE:FF";
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    bad = report;
    bad.lan_address = "10.0.0.2";
    bad.lan_port = 0;
    CHECK(module_transport_report_build(&bad, buffer, sizeof(buffer)) == 0);
    CHECK(buffer[0] == '\0');

    /* 缓冲区不足：返回 0 且保持空串，不截断输出。 */
    bad = report;
    char small[64];
    small[0] = 'x';
    CHECK(module_transport_report_build(&bad, small, sizeof(small)) == 0);
    CHECK(small[0] == '\0');
    CHECK(module_transport_report_build(&report, small, 1) == 0);

    /* module_instance 超过 64 字节（宿主/数据面上限）时拒绝。 */
    char large_instance[513];
    memset(large_instance, 'a', sizeof(large_instance) - 1);
    large_instance[sizeof(large_instance) - 1] = '\0';
    module_transport_report_t oversized = report;
    oversized.include_ble = false;
    oversized.include_boot_id = false;
    oversized.module_instance = large_instance;
    char huge[1024];
    CHECK(module_transport_report_build(&oversized, huge, sizeof(huge)) == 0);
}

static void check_package_reader(void)
{
    static const uint8_t json_data[] = "{\"name\":\"test\"}";
    static const uint8_t archive_data[] = {0, 1, 2, 3, 4, 5, 6, 7};
    const module_transport_package_assets_t assets = {
        .json_start = json_data,
        .json_end = json_data + sizeof(json_data) - 1,
        .archive_start = archive_data,
        .archive_end = archive_data + sizeof(archive_data),
    };
    uint8_t buffer[16];
    uint32_t total = 0;
    size_t count = module_transport_package_read("package.json", 0, buffer, sizeof(buffer),
                                                 &total, (void *)&assets);
    CHECK(count == sizeof(json_data) - 1 && total == sizeof(json_data) - 1);
    CHECK(memcmp(buffer, json_data, count) == 0);
    count = module_transport_package_read("package.tar.zst", 2, buffer, 3, &total,
                                          (void *)&assets);
    CHECK(count == 3 && total == sizeof(archive_data));
    CHECK(buffer[0] == 2 && buffer[2] == 4);
    count = module_transport_package_read("package.tar.zst", 100, buffer, sizeof(buffer),
                                          &total, (void *)&assets);
    CHECK(count == 0 && total == sizeof(archive_data));
    CHECK(module_transport_package_read("other.bin", 0, buffer, sizeof(buffer), &total,
                                        (void *)&assets) == 0);
    CHECK(module_transport_package_read(NULL, 0, buffer, sizeof(buffer), &total,
                                        (void *)&assets) == 0);
    CHECK(module_transport_package_read("package.json", 0, buffer, sizeof(buffer), &total, NULL) == 0);
    CHECK(module_transport_package_read("package.json", 0, NULL, sizeof(buffer), &total,
                                        (void *)&assets) == 0);
    const module_transport_package_assets_t empty = {0};
    CHECK(module_transport_package_read("package.json", 0, buffer, sizeof(buffer), &total,
                                        (void *)&empty) == 0);
}

int main(void)
{
    check_modes();
    check_report_variants();
    check_invalid_inputs();
    check_package_reader();
    puts("PASS: transport-report modes/report/package-reader");
    return 0;
}
