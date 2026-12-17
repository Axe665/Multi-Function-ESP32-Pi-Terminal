#include "module_transport_report.h"

#include "cJSON.h"

#include <string.h>

#define REPORT_MAX_BYTES 768U /* 桥板配置帧要求 payload_len < 768 */

static bool non_empty(const char *value)
{
    return value && value[0] != '\0';
}

static bool is_known_mode(const char *value)
{
    return value && (strcmp(value, "fixed_hotspot_lan") == 0 ||
                     strcmp(value, "fixed_ble") == 0 ||
                     strcmp(value, "dual_ble_first") == 0 ||
                     strcmp(value, "dual_lan_first") == 0);
}

static bool is_known_package(const char *value)
{
    return value && (strcmp(value, "data") == 0 ||
                     strcmp(value, "hotspot_lan") == 0);
}

static bool is_lower_hex(const char *value, size_t expected)
{
    if (!value || strlen(value) != expected) return false;
    for (size_t i = 0; i < expected; ++i) {
        const char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static bool is_ble_address(const char *value)
{
    if (!value || strlen(value) != 17) return false;
    for (size_t i = 0; i < 17; ++i) {
        const char c = value[i];
        if ((i % 3) == 2) {
            if (c != ':') return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

size_t module_transport_report_build(const module_transport_report_t *report,
                                     char *buffer, size_t capacity)
{
    if (!buffer || capacity == 0) return 0;
    buffer[0] = '\0';
    if (!report || capacity < 2) return 0;
    if (!is_known_mode(report->transport_mode) ||
        !is_known_package(report->package_transport) ||
        !non_empty(report->module_instance) ||
        strlen(report->module_instance) > 64 ||
        !is_lower_hex(report->pin_sha256, 64)) return 0;
    if (report->include_boot_id && !is_lower_hex(report->boot_id, 32)) return 0;
    if (report->include_ble) {
        if (!non_empty(report->ble_name) || strlen(report->ble_name) > 248) return 0;
        if (report->ble_address && !is_ble_address(report->ble_address)) return 0;
    }
    const bool has_lan = non_empty(report->lan_address);
    if (has_lan && report->lan_port == 0) return 0;

    cJSON *root = cJSON_CreateObject();
    if (!root) return 0;
    bool ok = cJSON_AddStringToObject(root, "schema", "module-transport-v1") != NULL &&
              cJSON_AddStringToObject(root, "transport_mode", report->transport_mode) != NULL &&
              cJSON_AddStringToObject(root, "package_transport", report->package_transport) != NULL &&
              cJSON_AddStringToObject(root, "module_instance", report->module_instance) != NULL &&
              cJSON_AddStringToObject(root, "pin_sha256", report->pin_sha256) != NULL;
    if (ok && report->include_boot_id)
        ok = cJSON_AddStringToObject(root, "boot_id", report->boot_id) != NULL;
    if (ok && report->include_ble) {
        ok = cJSON_AddStringToObject(root, "ble_name", report->ble_name) != NULL;
        if (ok && report->ble_address)
            ok = cJSON_AddStringToObject(root, "ble_address", report->ble_address) != NULL;
        if (ok)
            ok = cJSON_AddBoolToObject(root, "ble_key_ready", report->ble_key_ready) != NULL;
    }
    if (ok && has_lan) {
        ok = cJSON_AddStringToObject(root, "lan_address", report->lan_address) != NULL &&
             cJSON_AddNumberToObject(root, "lan_port", (double)report->lan_port) != NULL;
    }
    char *printed = ok ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    size_t length = 0;
    if (printed) {
        const size_t printed_length = strlen(printed);
        if (printed_length > 0 && printed_length < capacity &&
            printed_length < REPORT_MAX_BYTES) {
            memcpy(buffer, printed, printed_length + 1);
            length = printed_length;
        } else if (printed_length >= capacity) {
            buffer[0] = '\0';
        }
        cJSON_free(printed);
    }
    return length;
}
