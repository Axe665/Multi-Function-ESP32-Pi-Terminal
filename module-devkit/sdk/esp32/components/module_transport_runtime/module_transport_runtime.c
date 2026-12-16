#include "module_transport_runtime.h"

#include "module_transport_identity.h"
#include "module_transport_report.h"

#include "sdkconfig.h"

#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "linkit.h"
#include "module_data_tls.h"

#include <stdio.h>
#include <string.h>

/* 四种传输模式与 BT 配置的一致性检查（docs/design/module-ble-transport.md §6）。
 * 仅在工程使用标准 APP_PI_TRANSPORT_* Kconfig 时生效；其他工程显式传入模式。 */
#if ((defined(CONFIG_APP_PI_TRANSPORT_FIXED_BLE) && CONFIG_APP_PI_TRANSPORT_FIXED_BLE) || \
     (defined(CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST) && CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST) || \
     (defined(CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST) && CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST)) && \
    !(defined(CONFIG_BT_ENABLED) && CONFIG_BT_ENABLED)
#error "BLE/dual transport modes require CONFIG_BT_ENABLED=y and CONFIG_BT_NIMBLE_ENABLED=y"
#endif
#if defined(CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN) && CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN && \
    defined(CONFIG_BT_ENABLED) && CONFIG_BT_ENABLED
#error "LAN-only transport must be built with CONFIG_BT_ENABLED=n (remove NimBLE from the image)"
#endif


#define CONFIG_REPORT_CAPACITY 768U /* 桥板配置帧要求 payload_len < 768 */
#define CONFIG_CMD_MODULE_CONFIG_DEFAULT 0x03U
#define CONFIG_INTERVAL_MS_DEFAULT 1000U
#define RECOVERY_INTERVAL_MS_DEFAULT 5000U
#define DET_RELEASE_DELAY_MS 1200U
#define CONFIG_FRAME_GAP_MS 80U
#define LINKIT_TASK_STACK_BYTES 8192U
#define LINKIT_TASK_PRIORITY 8U
#define SERVICE_TASK_STACK_BYTES 4096U
#define SERVICE_TASK_PRIORITY 3U
#define LINK_STATUS_LOG_INTERVAL_MS 2000U
#define MODULE_INSTANCE_MAX 64U
#define TOKEN_MAX 256U
#define BLE_NAME_MAX 248U
#define MODULE_TYPE_MAX 32U
#define DISPLAY_NAME_MAX 64U
#define PACKAGE_PEER_MAX 31U

static const char *TAG = "MODULE_TRANSPORT";

static module_transport_runtime_config_t s_config;
static module_transport_linkit_config_t s_linkit;
static module_transport_wifi_ops_t s_wifi_ops;
static module_data_wifi_config_t s_wifi_sta;
static module_transport_identity_t s_identity;
static char s_instance[MODULE_INSTANCE_MAX + 1];
static char s_token[TOKEN_MAX + 1];
static char s_ble_name[BLE_NAME_MAX + 1];
static char s_module_type[MODULE_TYPE_MAX + 1];
static char s_display_name[DISPLAY_NAME_MAX + 1];
static char s_package_peer[PACKAGE_PEER_MAX + 1];
static char s_boot_id[33];
static char s_ble_address[18];
static bool s_boot_id_ready;
static bool s_ble_address_ready;
static bool s_initialized;
static bool s_started;
static bool s_wifi_ops_present;
static bool s_wifi_sta_present;

static TaskHandle_t s_service_task;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static module_transport_link_status_t s_link_status;
static bool s_lan_started;
static bool s_ble_started;
static bool s_pairing_requested;
static bool s_wifi_started;
static bool s_lan_was_up;
static bool s_package_http_started;
static bool s_package_http_wait_logged;

module_transport_mode_t module_transport_mode_from_kconfig(void)
{
#if defined(CONFIG_APP_PI_TRANSPORT_FIXED_BLE) && CONFIG_APP_PI_TRANSPORT_FIXED_BLE
    return MODULE_TRANSPORT_MODE_FIXED_BLE;
#elif defined(CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST) && CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST
    return MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST;
#elif defined(CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST) && CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST
    return MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST;
#else
    return MODULE_TRANSPORT_MODE_FIXED_HOTSPOT_LAN;
#endif
}

module_transport_package_t module_transport_package_from_kconfig(void)
{
#if defined(CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP) && CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP
    return MODULE_TRANSPORT_PACKAGE_HOTSPOT_LAN;
#else
    return MODULE_TRANSPORT_PACKAGE_DATA;
#endif
}

static bool copy_bounded(char *destination, size_t capacity,
                         const char *source, size_t max_length)
{
    if (!source) {
        destination[0] = '\0';
        return true;
    }
    const size_t length = strlen(source);
    if (length > max_length || length >= capacity) return false;
    memcpy(destination, source, length + 1);
    return true;
}

static bool mode_has_ble(void)
{
    return module_transport_mode_has_ble(s_config.mode);
}

static bool mode_has_lan(void)
{
    return module_transport_mode_has_lan(s_config.mode);
}

static void generate_boot_id(void)
{
    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    for (size_t i = 0; i < sizeof(random); ++i)
        snprintf(s_boot_id + 2 * i, 3, "%02x", random[i]);
    s_boot_id[32] = '\0';
    s_boot_id_ready = true;
}

static void read_ble_address(void)
{
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_BT) != ESP_OK) {
        s_ble_address_ready = false;
        ESP_LOGW(TAG, "read BLE MAC failed; ble_address will be omitted");
        return;
    }
    snprintf(s_ble_address, sizeof(s_ble_address), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    s_ble_address_ready = true;
}

static bool poll_lan(char *buffer, size_t capacity)
{
    if (buffer && capacity) buffer[0] = '\0';
    if (s_wifi_ops_present && s_wifi_ops.lan_ready)
        return s_wifi_ops.lan_ready(s_config.callback_context, buffer, capacity);
    if (s_wifi_sta_present)
        return module_data_wifi_get_ip(buffer, capacity);
    return false;
}

static bool resolve_package_peer(char *buffer, size_t capacity)
{
    if (buffer && capacity) buffer[0] = '\0';
    if (s_wifi_ops_present && s_wifi_ops.package_peer)
        return s_wifi_ops.package_peer(s_config.callback_context, buffer, capacity);
    if (s_package_peer[0] != '\0') {
        if (strlen(s_package_peer) >= capacity) return false;
        memcpy(buffer, s_package_peer, strlen(s_package_peer) + 1);
        return true;
    }
    return false;
}

static size_t build_transport_config(char *buffer, size_t capacity)
{
    char lan_address[20];
    const bool lan_ready = poll_lan(lan_address, sizeof(lan_address));
    const bool has_ble = mode_has_ble();
    module_transport_report_t report = {
        .transport_mode = module_transport_mode_name(s_config.mode),
        .package_transport = module_transport_package_name(s_config.package_transport),
        .module_instance = s_instance,
        .pin_sha256 = s_identity.pin_sha256,
        .include_boot_id = has_ble || s_config.report_boot_id_in_lan,
        .boot_id = s_boot_id,
        .include_ble = has_ble,
        .ble_name = s_ble_name,
        .ble_address = s_ble_address_ready ? s_ble_address : NULL,
        .ble_key_ready = has_ble ? module_data_service_ble_key_ready() : false,
        .lan_address = lan_ready ? lan_address : NULL,
        .lan_port = s_config.data_port,
    };
    return module_transport_report_build(&report, buffer, capacity);
}

static void update_link_status(bool ready, bool wired, uint32_t received)
{
    portENTER_CRITICAL(&s_status_mux);
    if (ready) s_link_status.ready = true;
    s_link_status.wired = wired;
    s_link_status.rx_frames += received;
    portEXIT_CRITICAL(&s_status_mux);
}

static const char *flow_state_label(linkit_flow_state_t state)
{
    switch (state) {
    case LINKIT_FLOW_S0_DISCONNECTED:        return "S0_DISCONNECTED";
    case LINKIT_FLOW_S1_ATTACH_DETECT:       return "S1_ATTACH_DETECT";
    case LINKIT_FLOW_S2_LOW_SPEED_HANDSHAKE: return "S2_HANDSHAKING";
    case LINKIT_FLOW_S3_HIGH_SPEED_SWITCH:   return "S3_HIGH_SPEED";
    case LINKIT_FLOW_S4_DUAL_MODE_RUNTIME:   return "S4_WIRED";
    case LINKIT_FLOW_S5_LINK_RECOVERY:       return "S5_RECOVERY";
    default:                                 return "UNKNOWN";
    }
}

static void linkit_task(void *arg)
{
    (void)arg;
    linkit_flow_state_t last_wired = (linkit_flow_state_t)-1;
    bool logged_wired = false;
    bool config_attempt_logged = false;
    bool config_success_logged = false;
    bool config_failure_logged = false;
    bool config_overflow_logged = false;
    TickType_t last_log_tick = 0;
    TickType_t last_config_tick = 0;
    linkit_rx_frame_t rx;

    ESP_LOGI(TAG, "LinkIt device pump started, waiting for WHO?...");
    update_link_status(true, false, 0);

    while (true) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(linkit_poll(0));

        uint32_t received = 0;
        while (linkit_read_frame(&rx, 0) == ESP_OK) {
            ++received;
            ESP_LOGD(TAG, "rx frame module=0x%02X msg=%u flags=0x%02X cmd=0x%02X len=%u",
                     rx.frame.module_id, rx.frame.msg_type, rx.frame.flags,
                     rx.frame.cmd_id, rx.frame.payload_len);
        }
        const bool wired = linkit_get_state() == LINKIT_STATE_WIRED;
        update_link_status(true, wired, received);

        const TickType_t config_now = xTaskGetTickCount();
        if (!wired) {
            /* 只在 WIRED 后发配置帧，并且配置帧后留 80 ms 间隔：桥板 v2.1 解析器
             * 只有一个接收槽，紧邻发送的帧会覆盖配置帧。SDK 自带 keepalive，
             * 这里不再额外发 0x7E。 */
            last_config_tick = 0;
        } else if (!last_config_tick ||
                   (config_now - last_config_tick) >= pdMS_TO_TICKS(s_linkit.config_interval_ms)) {
            last_config_tick = config_now;
            char config_buffer[CONFIG_REPORT_CAPACITY];
            const size_t config_length = build_transport_config(config_buffer, sizeof(config_buffer));
            if (config_length == 0U || config_length > LINKIT_FRAME_MAX_PAYLOAD) {
                if (!config_overflow_logged) {
                    ESP_LOGE(TAG, "module-transport-v1 frame build failed or exceeds %u bytes; host will not register this module",
                             (unsigned)LINKIT_FRAME_MAX_PAYLOAD);
                    config_overflow_logged = true;
                }
            } else {
                linkit_frame_t config_frame = {
                    .module_id = s_config.module_id,
                    .msg_type = LINKIT_MSG_STREAM,
                    .flags = LINKIT_FLAG_NONE,
                    .cmd_id = s_linkit.config_cmd_id,
                    .seq = 0,
                    .payload = (const uint8_t *)config_buffer,
                    .payload_len = (uint16_t)config_length,
                };
                const esp_err_t send_err = linkit_write_frame(&config_frame, 0);
                if (!config_attempt_logged) {
                    ESP_LOGI(TAG, "module config attempt linkit_state=%d mode=%s package=%s result=%s",
                             (int)linkit_get_state(),
                             module_transport_mode_name(s_config.mode),
                             module_transport_package_name(s_config.package_transport),
                             esp_err_to_name(send_err));
                    config_attempt_logged = true;
                }
                if (send_err == ESP_OK && !config_success_logged) {
                    ESP_LOGI(TAG, "module transport config sent mode=%s package=%s result=ESP_OK",
                             module_transport_mode_name(s_config.mode),
                             module_transport_package_name(s_config.package_transport));
                    config_success_logged = true;
                    config_failure_logged = false;
                } else if (send_err != ESP_OK && send_err != ESP_ERR_LINKIT_NOT_LINKED &&
                           !config_failure_logged) {
                    ESP_LOGW(TAG, "module transport config send failed result=%s", esp_err_to_name(send_err));
                    config_failure_logged = true;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(CONFIG_FRAME_GAP_MS));
        }

        vTaskDelay(pdMS_TO_TICKS(10));

        const TickType_t now_tick = xTaskGetTickCount();
        if ((now_tick - last_log_tick) < pdMS_TO_TICKS(LINK_STATUS_LOG_INTERVAL_MS)) continue;
        last_log_tick = now_tick;

        linkit_link_status_t status = {0};
        if (linkit_get_link_status(&status) != ESP_OK) {
            ESP_LOGW(TAG, "[LINK] status unavailable");
            continue;
        }
        if (status.wired_state == LINKIT_FLOW_S4_DUAL_MODE_RUNTIME) {
            if (!logged_wired) {
                ESP_LOGI(TAG, "==== HANDSHAKE OK -> WIRED ====");
                logged_wired = true;
            }
            ESP_LOGI(TAG, "[LINK] %s peer=%02X:%02X:%02X:%02X:%02X:%02X type=%s mtu=%u",
                     flow_state_label(status.wired_state),
                     status.peer_mac[0], status.peer_mac[1], status.peer_mac[2],
                     status.peer_mac[3], status.peer_mac[4], status.peer_mac[5],
                     status.module_type, status.active_mtu);
        } else if (status.wired_state != last_wired) {
            ESP_LOGI(TAG, "[LINK] %s -> %s waiting for handshake",
                     flow_state_label(last_wired), flow_state_label(status.wired_state));
            logged_wired = false;
            last_config_tick = 0;
        }
        last_wired = status.wired_state;
    }
}

static esp_err_t init_device_det(int gpio)
{
    if (gpio < 0) return ESP_OK;
    /* 先作为输入释放 DET，释放时间必须长于桥板 400ms 的移除去抖；然后拉低
     * 表示 attached。 */
    const gpio_config_t input = {
        .pin_bit_mask = 1ULL << (unsigned)gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&input);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(DET_RELEASE_DELAY_MS));
    err = gpio_set_level((gpio_num_t)gpio, 0);
    if (err != ESP_OK) return err;
    return gpio_set_direction((gpio_num_t)gpio, GPIO_MODE_OUTPUT);
}

static esp_err_t install_linkit(void)
{
    const linkit_ext_desc_t descriptor = {
        .ext_version = 1,
        .module_id = s_config.module_id,
        .frame_proto_min = 0x0201,
        .frame_proto_max = 0x0201,
        .mtu_uart = LINKIT_FRAME_MAX_PAYLOAD,
        .mtu_espnow = 0,
        .uart_high_baud = 2000000,
        .pin_mux_caps = LINKIT_MUX_UART_DEFAULT,
        .feature_caps = LINKIT_FC_FRAME_V21 | LINKIT_FC_STREAM,
    };
    linkit_device_config_t config = LINKIT_DEVICE_CONFIG_DEFAULT();
    config.device_ext_desc = &descriptor;
    config.espnow.ownership = LINKIT_ESPNOW_OWNERSHIP_DISABLED;
    return linkit_device_install(&config);
}

static bool service_ready(void)
{
    return mode_has_lan() ? s_lan_started : s_ble_started;
}

static void maybe_start_pairing(void)
{
    if (!mode_has_ble() || mode_has_lan()) return;
    if (!s_ble_started || s_pairing_requested) return;
    if (module_data_service_ble_key_ready()) {
        s_pairing_requested = true;
        ESP_LOGI(TAG, "BLE session key already provisioned; LAN pairing entry stays closed");
        return;
    }
    const esp_err_t err = module_data_service_start_pairing();
    if (err == ESP_OK) {
        s_pairing_requested = true;
        ESP_LOGI(TAG, "BLE not paired: temporary LAN pairing entry open on port %u",
                 (unsigned)s_config.data_port);
    } else if (err == ESP_ERR_INVALID_STATE && module_data_service_ble_key_ready()) {
        /* 检查与启动之间密钥已写入：视为已配对，不再重开入口。 */
        s_pairing_requested = true;
    } else {
        ESP_LOGW(TAG, "BLE pairing LAN entry unavailable: %s; retry scheduled", esp_err_to_name(err));
    }
}

static module_data_config_t data_service_config(void)
{
    const module_data_config_t config = {
        .module_id = s_config.module_id,
        .module_instance = s_instance,
        .token = s_token,
        .port = s_config.data_port,
        .module_type = s_config.module_type,
        .display_name = s_config.display_name,
        .boot_id = mode_has_ble() ? (s_boot_id_ready ? s_boot_id : NULL) : NULL,
    };
    return config;
}

static void start_data_service_once(void)
{
    if (!s_config.data_service_enabled) return;
    const module_data_config_t config = data_service_config();
    if (mode_has_lan()) {
        if (!s_lan_started) {
            const esp_err_t err = module_data_service_start(&config, s_config.command_callback,
                                                            s_config.command_context);
            if (err == ESP_OK) {
                s_lan_started = true;
                ESP_LOGI(TAG, "LAN data service ready mode=%s", module_transport_mode_name(s_config.mode));
            } else {
                ESP_LOGW(TAG, "module data service start failed: %s; LinkIt/sensors remain active, retry scheduled",
                         esp_err_to_name(err));
            }
        }
        if (s_lan_started && mode_has_ble() && !s_ble_started) {
            const esp_err_t err = module_data_service_start_ble(s_ble_name);
            if (err == ESP_OK) {
                s_ble_started = true;
                ESP_LOGI(TAG, "BLE GATT service ready name=%s", s_ble_name);
            } else {
                ESP_LOGW(TAG, "BLE data service unavailable: %s; retry scheduled", esp_err_to_name(err));
            }
        }
    } else if (mode_has_ble()) {
        if (!s_ble_started) {
            const esp_err_t err = module_data_service_start_ble_only(
                &config, s_config.command_callback, s_config.command_context, s_ble_name);
            if (err == ESP_OK) {
                s_ble_started = true;
                ESP_LOGI(TAG, "BLE-only service ready name=%s", s_ble_name);
            } else {
                ESP_LOGW(TAG, "BLE-only data service unavailable: %s; retry scheduled",
                         esp_err_to_name(err));
            }
        }
        if (s_ble_started) maybe_start_pairing();
    }
}

static void start_wifi_once(void)
{
    if (s_wifi_started) return;
    if (s_wifi_ops_present) {
        if (s_wifi_ops.start) {
            const esp_err_t err = s_wifi_ops.start(s_config.callback_context);
            if (err == ESP_OK) s_wifi_started = true;
            else ESP_LOGW(TAG, "WiFi start failed: %s; retry scheduled", esp_err_to_name(err));
        } else {
            /* init 已启动连接，或由适配器自行驱动重连。 */
            s_wifi_started = true;
        }
    } else if (s_wifi_sta_present) {
        const esp_err_t err = module_data_wifi_start(&s_wifi_sta);
        if (err == ESP_OK) {
            s_wifi_started = true;
        } else {
            ESP_LOGW(TAG, "WiFi station connection failed: %s; LinkIt/sensors remain active, retry scheduled",
                     esp_err_to_name(err));
        }
    } else {
        s_wifi_started = true;
    }
}

static void maybe_start_package_http(void)
{
    if (s_config.package_transport != MODULE_TRANSPORT_PACKAGE_HOTSPOT_LAN) return;
    if (s_package_http_started || !service_ready()) return;
    if (s_config.package_http_port == 0 || !s_config.package_reader) {
        if (!s_package_http_wait_logged) {
            ESP_LOGW(TAG, "hotspot package HTTP not configured; package_transport=hotspot_lan cannot be served");
            s_package_http_wait_logged = true;
        }
        return;
    }
    char peer[20];
    if (!resolve_package_peer(peer, sizeof(peer)) || peer[0] == '\0' ||
        strcmp(peer, "0.0.0.0") == 0) {
        if (!s_package_http_wait_logged) {
            ESP_LOGW(TAG, "hotspot package HTTP waiting for allowed peer address");
            s_package_http_wait_logged = true;
        }
        return;
    }
    const esp_err_t err = module_data_service_start_package_http(s_config.package_http_port, peer);
    if (err == ESP_OK) {
        s_package_http_started = true;
        s_package_http_wait_logged = false;
        ESP_LOGI(TAG, "hotspot package HTTP endpoint ready on port %u peer=%s",
                 (unsigned)s_config.package_http_port, peer);
    } else if (!s_package_http_wait_logged) {
        ESP_LOGW(TAG, "hotspot package HTTP start failed: %s; retry scheduled", esp_err_to_name(err));
        s_package_http_wait_logged = true;
    }
}

static void service_task(void *arg)
{
    (void)arg;
    const TickType_t interval = pdMS_TO_TICKS(s_config.recovery_interval_ms);
    ESP_LOGI(TAG, "transport recovery task started interval_ms=%u",
             (unsigned)s_config.recovery_interval_ms);
    while (true) {
        start_data_service_once();
        start_wifi_once();

        char ip[20];
        const bool lan_up = poll_lan(ip, sizeof(ip));
        if (lan_up) {
            if (!s_lan_was_up) {
                if (mode_has_lan()) module_data_service_refresh_mdns();
                ESP_LOGI(TAG, "LAN ready ip=%s", ip);
                if (s_config.on_lan_ready)
                    s_config.on_lan_ready(ip, s_config.callback_context);
            }
            s_lan_was_up = true;
            maybe_start_package_http();
        } else {
            if (s_lan_was_up) {
                ESP_LOGW(TAG, "LAN lost; hotspot package endpoint will be stopped");
            }
            s_lan_was_up = false;
            s_package_http_wait_logged = false;
            if (s_package_http_started) {
                module_data_service_stop_package_http();
                s_package_http_started = false;
            }
            if (s_wifi_started && s_wifi_ops_present && s_wifi_ops.retry)
                s_wifi_ops.retry(s_config.callback_context);
        }
        vTaskDelay(interval);
    }
}

esp_err_t module_transport_runtime_init(const module_transport_runtime_config_t *config)
{
    if (!config || s_initialized) return ESP_ERR_INVALID_STATE;
    if (!module_transport_mode_name(config->mode) ||
        !module_transport_package_name(config->package_transport)) return ESP_ERR_INVALID_ARG;
    if (!config->linkit || config->module_id == 0) return ESP_ERR_INVALID_ARG;

    memset(&s_config, 0, sizeof(s_config));
    s_config = *config;
    if (!copy_bounded(s_instance, sizeof(s_instance), config->module_instance, MODULE_INSTANCE_MAX))
        return ESP_ERR_INVALID_SIZE;
    if (s_instance[0] == '\0') return ESP_ERR_INVALID_ARG;
    if (!copy_bounded(s_token, sizeof(s_token), config->token, TOKEN_MAX)) return ESP_ERR_INVALID_SIZE;
    if (!copy_bounded(s_ble_name, sizeof(s_ble_name), config->ble_name, BLE_NAME_MAX))
        return ESP_ERR_INVALID_SIZE;
    if (!copy_bounded(s_module_type, sizeof(s_module_type), config->module_type, MODULE_TYPE_MAX))
        return ESP_ERR_INVALID_SIZE;
    if (!copy_bounded(s_display_name, sizeof(s_display_name), config->display_name, DISPLAY_NAME_MAX))
        return ESP_ERR_INVALID_SIZE;
    if (!copy_bounded(s_package_peer, sizeof(s_package_peer), config->package_http_peer, PACKAGE_PEER_MAX))
        return ESP_ERR_INVALID_SIZE;
    if (mode_has_ble() && s_ble_name[0] == '\0') return ESP_ERR_INVALID_ARG;
    if (config->data_service_enabled) {
        if (s_token[0] == '\0' || config->data_port == 0) return ESP_ERR_INVALID_ARG;
        if (config->package_transport == MODULE_TRANSPORT_PACKAGE_HOTSPOT_LAN &&
            (config->package_http_port == 0 || !config->package_reader)) return ESP_ERR_INVALID_ARG;
    }
    if (!config->identity_nvs_namespace || !config->identity_cert_key || !config->identity_key_key)
        return ESP_ERR_INVALID_ARG;

    s_linkit = *config->linkit;
    if (s_linkit.det_gpio < -1) return ESP_ERR_INVALID_ARG;
    if (s_linkit.config_cmd_id == 0) s_linkit.config_cmd_id = CONFIG_CMD_MODULE_CONFIG_DEFAULT;
    if (s_linkit.config_interval_ms == 0) s_linkit.config_interval_ms = CONFIG_INTERVAL_MS_DEFAULT;
    s_config.linkit = &s_linkit;

    s_config.module_instance = s_instance;
    s_config.token = s_token;
    s_config.ble_name = s_ble_name;
    s_config.module_type = s_module_type[0] ? s_module_type : NULL;
    s_config.display_name = s_display_name[0] ? s_display_name : NULL;
    s_config.package_http_peer = s_package_peer[0] ? s_package_peer : NULL;

    if (config->wifi) {
        s_wifi_ops = *config->wifi;
        s_wifi_ops_present = true;
        s_config.wifi = &s_wifi_ops;
    } else {
        s_config.wifi = NULL;
    }
    if (config->wifi_sta_config) {
        s_wifi_sta = *config->wifi_sta_config;
        s_wifi_sta_present = true;
        s_config.wifi_sta_config = &s_wifi_sta;
    } else {
        s_config.wifi_sta_config = NULL;
    }
    if (s_config.recovery_interval_ms == 0) s_config.recovery_interval_ms = RECOVERY_INTERVAL_MS_DEFAULT;

    memset(&s_link_status, 0, sizeof(s_link_status));
    s_boot_id[0] = '\0';
    s_ble_address[0] = '\0';
    s_boot_id_ready = false;
    s_ble_address_ready = false;
    s_started = false;
    s_lan_started = false;
    s_ble_started = false;
    s_pairing_requested = false;
    s_wifi_started = false;
    s_lan_was_up = false;
    s_package_http_started = false;
    s_package_http_wait_logged = false;

    /* 射频初始化先于身份生成：部分模块依赖 Wi-Fi 射频提供随机源。
     * DET/LinkIt 与数据面服务在 start 阶段启动。 */
    if (s_wifi_ops_present && s_wifi_ops.init) {
        const esp_err_t err = s_wifi_ops.init(s_config.callback_context);
        if (err != ESP_OK) return err;
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    const module_transport_identity_config_t identity_config = {
        .module_id = config->module_id,
        .nvs_namespace = config->identity_nvs_namespace,
        .cert_key = config->identity_cert_key,
        .key_key = config->identity_key_key,
    };
    err = module_transport_identity_load_or_create(&identity_config, &s_identity);
    if (err != ESP_OK) return err;
    module_data_tls_set_identity(s_identity.cert_pem, s_identity.key_pem, s_identity.pin_sha256);

    if (mode_has_ble() || s_config.report_boot_id_in_lan) generate_boot_id();
    if (mode_has_ble()) {
        read_ble_address();
        ESP_LOGI(TAG, "transport mode=%s package=%s boot_id=%s ble_name=%s",
                 module_transport_mode_name(s_config.mode),
                 module_transport_package_name(s_config.package_transport),
                 s_boot_id, s_ble_name);
    } else {
        ESP_LOGI(TAG, "transport mode=%s package=%s",
                 module_transport_mode_name(s_config.mode),
                 module_transport_package_name(s_config.package_transport));
    }
    s_initialized = true;
    return ESP_OK;
}

esp_err_t module_transport_runtime_start(void)
{
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (s_started) return ESP_ERR_INVALID_STATE;

    esp_err_t err = init_device_det(s_linkit.det_gpio);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "configure DET failed: %s", esp_err_to_name(err));
        return err;
    }
    err = install_linkit();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LinkIt device install failed: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(linkit_task, "linkit_service", LINKIT_TASK_STACK_BYTES, NULL,
                    LINKIT_TASK_PRIORITY, NULL) != pdPASS) {
        (void)linkit_uninstall();
        return ESP_ERR_NO_MEM;
    }
    update_link_status(true, false, 0);
    s_started = true;

    if (s_config.data_service_enabled) {
        if (s_config.package_reader)
            module_data_service_set_package_reader(s_config.package_reader,
                                                   s_config.package_reader_context);
        start_data_service_once();
        if (xTaskCreate(service_task, "transport_recovery", SERVICE_TASK_STACK_BYTES, NULL,
                        SERVICE_TASK_PRIORITY, &s_service_task) != pdPASS) {
            ESP_LOGE(TAG, "failed to create transport recovery task");
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

const char *module_transport_runtime_boot_id(void)
{
    return s_boot_id;
}

const char *module_transport_runtime_pin_sha256(void)
{
    return s_identity.pin_sha256;
}

bool module_transport_runtime_ble_key_ready(void)
{
    return module_data_service_ble_key_ready();
}

bool module_transport_runtime_lan_ready(char *buffer, size_t capacity)
{
    return poll_lan(buffer, capacity);
}

void module_transport_runtime_link_status(module_transport_link_status_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_status_mux);
    *out = s_link_status;
    portEXIT_CRITICAL(&s_status_mux);
}
