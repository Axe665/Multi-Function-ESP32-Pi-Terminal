#include "esp_check.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "sdkconfig.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "mbedtls/sha256.h"

#include "linkit.h"
#include "linkit_pins.h"
#include "linkit_ctx.h"
#include "bridge_pins.h"
#include "rfid_service.h"
#include "max17043.h"
#include "pbr_secure.h"

#define LINKIT_TASK_STACK_BYTES 16384U
#define LINKIT_TASK_PRIORITY    8U

#define POGO_HOST_MODULE_ID     0x00u /* module_id used when host sends frames */
#define POGO_CMD_KEEPALIVE      0x7Eu
#define POGO_CMD_MODULE_CONFIG  0x03u
#define POGO_HEARTBEAT_MS       1000U

/* The S3 devkit CH340 is wired to UART0 (GPIO43/44). LinkIt stays on UART1. */
#define PBRIDGE_UART            UART_NUM_0
#define PBRIDGE_BAUD            115200
#define PBRIDGE_ANNOUNCE_MS      3000U
#define PBRIDGE_BATTERY_MS       5000U
#define PBRIDGE_RFID_STATUS_MS   5000U
/* 宿主会周期重发 rfid_key（20 s）。超过该窗口没有任何已认证的宿主帧时，
 * 认为 PBR 会话已失联，清掉桥板 RAM 里的 UID 索引密钥。 */
#define PBRIDGE_RFID_KEY_IDLE_US (60LL * 1000LL * 1000LL)

/* PBR secure v1 测试身份：P-256 私钥/公钥由本机生成，Pi 侧用
 * securityService.pairBridge("br-test-01", <pub hex>) 注册后才能握手。 */
static const uint8_t k_pbr_bridge_priv[32] = {
    0xa5, 0xe8, 0xeb, 0x50, 0xf9, 0x77, 0x0c, 0xca, 0x83, 0xa4, 0xe0, 0x74, 0xd6, 0x37, 0xef, 0xb3,
    0xcc, 0x44, 0x8f, 0xb4, 0x69, 0x98, 0x0c, 0x82, 0x75, 0xb6, 0x12, 0xe8, 0x21, 0x53, 0x9a, 0x67};
static const uint8_t k_pbr_bridge_pub[65] = {
    0x04, 0xf0, 0x0a, 0x06, 0xbe, 0x55, 0x43, 0x2c, 0x20, 0x83, 0x7b, 0x95, 0x51, 0x3d, 0x08, 0xb2,
    0x97, 0x2b, 0x3e, 0xc6, 0x41, 0x96, 0xe2, 0xc9, 0xdd, 0xce, 0xe2, 0x61, 0x28, 0xe6, 0x13, 0x84,
    0x2b, 0xd6, 0x9a, 0xc8, 0xd8, 0x57, 0x77, 0x37, 0x5b, 0x21, 0xcf, 0xe6, 0x42, 0x92, 0x30, 0x1c,
    0x8d, 0x9a, 0x90, 0x0b, 0x12, 0x77, 0x93, 0x0e, 0xc0, 0xd9, 0x1a, 0x99, 0x08, 0xcb, 0xd9, 0xdc,
    0xa7};
#define PBR_BRIDGE_KEY_ID 0x24u
#define PBR_BRIDGE_ID "br-test-01"

#define PBRIDGE_TX_GPIO         BRIDGE_UART_TX_GPIO
#define PBRIDGE_RX_GPIO         BRIDGE_UART_RX_GPIO
#define PBRIDGE_MODULE_ID       CONFIG_PBRIDGE_MODULE_ID
#define PBRIDGE_INSTANCE        CONFIG_PBRIDGE_INSTANCE
#define PBRIDGE_MAX_PAYLOAD     2048U

static const char *TAG = "POGO_HOST";
static uint32_t s_pbr_sequence = 1;
/* 所有 p0-control-v1 逻辑事件共用一个 event_id 分配器：link 事件与 RFID 事件
 * 的 event_id 不能碰撞，否则 Pi 端去重表会把后一个当成重复事件丢掉。 */
static uint32_t s_event_id_seq;
/* 最近一次收到已认证（AEAD 解开）宿主帧的单调时间。用于在宿主失联时清理
 * 只属于该 PBR 会话的 RAM 密钥。 */
static int64_t s_last_secure_frame_us;
static SemaphoreHandle_t s_pbr_tx_mutex;
static uint8_t s_control_rx[14 + PBRIDGE_MAX_PAYLOAD];
static size_t s_control_rx_length;
static int64_t s_control_partial_since;
static uint32_t s_control_sequence;
static bool s_have_control_sequence;
/* 一个模块槽的全部运行状态。桥板带两个槽时，这里一份变两份；
 * 与 linkit 上下文一一对应（ctx 管链路，slot 管桥板上报）。 */
typedef struct {
    int slot_id;
    linkit_ctx_t *ctx;

    bool contact_attached;
    bool module_config_valid;
    uint8_t peer_module_id;
    char module_instance[65];
    bool module_has_instance;
    /* 契约 §2 新传输字段：boot_id / ble_name / ble_address / ble_key_ready /
     * lan_address / lan_port。桥板只做结构校验并按原样透传，不解释取值。 */
    char module_boot_id[33];
    bool module_has_boot_id;
    char module_ble_name[64];
    bool module_has_ble_name;
    char module_ble_address[18];
    bool module_has_ble_address;
    bool module_ble_key_ready;
    bool module_has_ble_key_ready;
    char module_lan_address[16];
    bool module_has_lan_address;
    int  module_lan_port;
    bool module_has_lan_port;
    bool module_has_package_available;
    bool module_package_available;
    char module_transport_mode[32];
    char module_package_transport[24];
    char module_pin_sha256[65];
    uint8_t module_mac[6];
    char module_type[LINKIT_MODULE_TYPE_LEN];
    bool module_identity_valid;

    /* pump 循环里的状态 */
    bool pbr_attached;
    bool last_authenticated;
    uint8_t pbr_module_id;
    TickType_t last_pbr_announce_tick;
    TickType_t removal_since;
    TickType_t last_hb_tick;
    TickType_t last_log_tick;
    linkit_state_t last_linkit_state;
    linkit_flow_state_t last_wired;
    bool logged_wired;
    /* 绑定代次计数器：新链路真正建立（WIRED 上升沿）时 +1，
     * detach 成功发出后再 +1，为下一次插入准备新代次。
     * detach 自身必须携带当前绑定的代次（Pi SlotRouter::release 要求相等），
     * 所以不能在发 detach 前先递增；也不能用 30 秒定时器搅动在线绑定的代次。 */
    uint32_t gen_seq;
} bridge_slot_t;

#define BRIDGE_SLOT_COUNT 2
static bridge_slot_t g_slots[BRIDGE_SLOT_COUNT];
/* 单任务顺序轮询两个槽：pump 开始时切到对应槽，所有 s_* 宏随之生效。 */
static bridge_slot_t *g_active;

#define s_contact_attached      (g_active->contact_attached)
#define s_module_config_valid   (g_active->module_config_valid)
#define s_peer_module_id        (g_active->peer_module_id)
#define s_module_instance       (g_active->module_instance)
#define s_module_has_instance   (g_active->module_has_instance)
#define s_module_boot_id        (g_active->module_boot_id)
#define s_module_has_boot_id    (g_active->module_has_boot_id)
#define s_module_ble_name       (g_active->module_ble_name)
#define s_module_has_ble_name   (g_active->module_has_ble_name)
#define s_module_ble_address    (g_active->module_ble_address)
#define s_module_has_ble_address (g_active->module_has_ble_address)
#define s_module_ble_key_ready  (g_active->module_ble_key_ready)
#define s_module_has_ble_key_ready (g_active->module_has_ble_key_ready)
#define s_module_lan_address    (g_active->module_lan_address)
#define s_module_has_lan_address (g_active->module_has_lan_address)
#define s_module_lan_port       (g_active->module_lan_port)
#define s_module_has_lan_port   (g_active->module_has_lan_port)
#define s_module_has_package_available (g_active->module_has_package_available)
#define s_module_package_available     (g_active->module_package_available)
#define s_module_transport_mode (g_active->module_transport_mode)
#define s_module_package_transport (g_active->module_package_transport)
#define s_module_pin_sha256     (g_active->module_pin_sha256)
#define s_module_mac            (g_active->module_mac)
#define s_module_type           (g_active->module_type)
#define s_module_identity_valid (g_active->module_identity_valid)

/* 最近一次链路帧里对端自报的 product_id。桥板不写死产品号：模块在 LNK1
 * 帧里带自己的 ID（花盘 0x50 / 啸天 0x51），透传即可 —— 接新模块只要它自报
 * ID，就不用改桥板固件。报通用类型 1 的旧模块仍回退编译期配置。 */

/* 桥板是通用链路层，不认识任何具体产品：模块在 module-transport-v1 里自报
 * 什么，桥板就原样透传什么。下面这些只是透传缓冲区，不参与取值判断，
 * 所以新增模块（instance 前缀、BLE 名等不同）不需要改桥板固件。
 *
 * 与 Pi 侧 TransportPolicy::applyModuleConfig 对齐：被消费的是
 * schema / transport_mode / package_transport / pin_sha256 以及契约 §2 的
 * boot_id / ble_name / ble_address / ble_key_ready / lan_address / lan_port；
 * package_available 原样透传。旧的业务直连字段 business_adapter / https_port
 * 已从桥板移除，不再解析、不再转发；设备直连在宿主侧同样不受支持。 */

/* 只做结构性校验（非空、长度、可打印、无 JSON 转义字符），**不校验前缀或取值**。
 * 前缀是产品约定，属于模块自己和 Pi 的事，不该由桥板规定——一旦桥板认前缀，
 * 接新产品就又要改桥板固件。 */
static bool valid_module_ident(const char *s, size_t max_len) {
    if (!s) return false;
    const size_t n = strlen(s);
    if (n == 0 || n >= max_len) return false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x21 || c > 0x7e) return false;   /* 排除空白与控制字符 */
        if (c == '"' || c == '\\') return false;  /* 防止拼进 JSON 时被转义 */
    }
    return true;
}

/* 新传输字段只做结构性校验，取值语义由宿主 TransportPolicy 判定，避免桥板与
 * 宿主的判定集再次漂移。 */
static bool valid_hex32(const char *s) {
    if (!s || strlen(s) != 32U) return false;
    for (size_t i = 0; i < 32U; ++i) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

/* ble_name 可含空格；仍必须排除引号、反斜杠与控制字符，防止拼进 JSON 时注入。 */
static bool valid_json_text(const char *s, size_t max_len) {
    if (!s) return false;
    const size_t n = strlen(s);
    if (n == 0 || n >= max_len) return false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7e) return false;
        if (c == '"' || c == '\\') return false;
    }
    return true;
}

/* 传输模式取值集与 Pi 侧 TransportPolicy 对齐：固定单模两种 + 双模两种。 */
static bool valid_transport_mode(const char *mode) {
    return mode != NULL &&
        (!strcmp(mode, "fixed_hotspot_lan") || !strcmp(mode, "fixed_ble") ||
         !strcmp(mode, "dual_ble_first") || !strcmp(mode, "dual_lan_first"));
}

/* BLE MAC：aa:bb:cc:dd:ee:ff（小写冒号）。 */
static bool valid_ble_address(const char *s) {
    if (!s || strlen(s) != 17U) return false;
    for (size_t i = 0; i < 17U; ++i) {
        if (i % 3 == 2) {
            if (s[i] != ':') return false;
        } else if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) {
            return false;
        }
    }
    return true;
}
// 模块公钥指纹（SHA256，64 个 hex）。LAN 数据面改成 TLS 后，Pi 端靠它做
// 证书固定；桥板只负责透传，不解析也不校验它的内容。

// 模块设备绑定用的物理指纹原料（设计 §3.1）。来源是 linkit 握手：
// peer_mac = 模块报的 ESP_MAC_WIFI_STA，module_type = 握手包里的 16 字节定长字段。
// 只有握手成功且 MAC 非全零时才有效；否则 attach 不带 module_uid（宁缺勿造零值）。

/* 模块指纹：module_uid = SHA256(module_mac ‖ module_type)[0:16] → 32 hex。
 *
 * 主机端 pi_terminal/src/protocol/control_event.cpp 只校验它是 32 hex，真正的
 * 比对在 DeviceBindingManager；模块固件的 mDNS TXT（uid=）必须广播**同一个**值，
 * 因此两侧的哈希输入布局必须逐字节一致，任何一侧改了都要同时改另一侧：
 *   输入 = 6 字节 MAC（ESP_MAC_WIFI_STA）
 *        + 16 字节定长 module_type（不足补 0，与 linkit_handshake_t.module_type
 *          的字段布局一致；桥板与模块都只取前 LINKIT_MODULE_TYPE_LEN 字节）
 * 输出固定 32 个小写 hex + NUL；失败返回 false，调用方必须当成"没有指纹"。
 */
static bool pbridge_module_uid(const uint8_t mac[6], const char *module_type, char out[33])
{
    if (mac == NULL || out == NULL) return false;
    // 空/NULL 型号必须与模块固件回退到同一个默认值，否则同一台设备两侧算出
    // 不同 uid（对拍已覆盖：module_data_module_uid 也回退 "GENERIC"）。
    static const char kDefaultType[] = "GENERIC";
    const char *type = (module_type != NULL && module_type[0] != '\0') ? module_type : kDefaultType;
    uint8_t input[6 + LINKIT_MODULE_TYPE_LEN];
    memset(input, 0, sizeof(input));
    memcpy(input, mac, 6);
    size_t type_len = strnlen(type, LINKIT_MODULE_TYPE_LEN);
    if (type_len > LINKIT_MODULE_TYPE_LEN) type_len = LINKIT_MODULE_TYPE_LEN;
    memcpy(input + 6, type, type_len);

    unsigned char digest[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    const int started = mbedtls_sha256_starts(&ctx, 0);
    const int updated = started == 0 ? mbedtls_sha256_update(&ctx, input, sizeof(input)) : -1;
    const int finished = updated == 0 ? mbedtls_sha256_finish(&ctx, digest) : -1;
    mbedtls_sha256_free(&ctx);
    if (finished != 0) return false;

    for (int i = 0; i < 16; ++i) snprintf(out + i * 2, 3, "%02x", digest[i]);
    out[32] = '\0';
    return true;
}

static uint16_t pbr_crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

static uint32_t pbr_next_event_id(void)
{
    uint32_t id = __atomic_add_fetch(&s_event_id_seq, 1, __ATOMIC_RELAXED);
    if (id == 0) id = __atomic_add_fetch(&s_event_id_seq, 1, __ATOMIC_RELAXED);
    return id;
}

static void pbr_put_le16(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

static void pbr_put_le32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static bool pbr_send_frame_raw(uint8_t kind, const uint8_t *payload, size_t length)
{
    if (!payload || !s_pbr_tx_mutex) return false;
    if (length > PBRIDGE_MAX_PAYLOAD) return false;
    /* Lock sequence allocation AND the complete UART write across both tasks. */
    if (xSemaphoreTake(s_pbr_tx_mutex, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    uint8_t frame[14 + PBRIDGE_MAX_PAYLOAD];
    memcpy(frame, "PBR1", 4); frame[4] = 1; frame[5] = kind;
    pbr_put_le32(frame + 6, s_pbr_sequence++);
    if (!s_pbr_sequence) s_pbr_sequence = 1;
    pbr_put_le16(frame + 10, (uint16_t)length);
    memcpy(frame + 12, payload, length);
    pbr_put_le16(frame + 12 + length, pbr_crc16(frame + 4, 8 + length));
    size_t sent = 0;
    while (sent < 14 + length) {
        const int written = uart_write_bytes(PBRIDGE_UART, frame + sent, 14 + length - sent);
        if (written <= 0) {
            xSemaphoreGive(s_pbr_tx_mutex);
            return false;
        }
        sent += (size_t)written;
    }
    /* uart_write_bytes copies into the driver ring; FIFO order is preserved. */
    xSemaphoreGive(s_pbr_tx_mutex);
    return true;
}

/* 认证后事件必须带 bridge_id（Pi 侧 §6.4 会逐字节比对），再整体封 AEAD。 */
static bool pbr_send_frame(uint8_t kind, const char *json)
{
    if (!json) return false;
    char with_id[PBRIDGE_MAX_PAYLOAD];
    const char *payload_json = json;
    const char *bridge_id = pbr_secure_bridge_id();
    if (pbr_secure_authenticated() && bridge_id && bridge_id[0] && json[0] == '{') {
        char boot_id[33];
        char session_id[33];
        char generation[33];
        pbr_secure_boot_id_hex32(boot_id);
        pbr_secure_session_id_hex(session_id);
        /* 每槽独立代次：boot_id 前缀 + 槽号 + 代次计数器。两槽同代次会让
         * Pi 的 SlotRouter 判成「同一代次声称两台设备」→ Conflict 全拒。 */
        /* generation = boot_id 前 8 位 + 槽号(6 hex) + 代次计数器(18 hex)，共 32 位 hex。
         * 前 8 位必须等于 boot_id4（Pi 侧逐字节比对）；后段带槽号和代次。
         * 每次新链路/detach 成功后换代次；detach 自身必须用发出时的当前代次，
         * 否则 Pi 的 SlotRouter::release() 会判 GENERATION_MISMATCH。 */
        const int tx_slot = g_active ? g_active->slot_id : 0;
        memcpy(generation, boot_id, 8);
        snprintf(generation + 8, sizeof(generation) - 8, "%06x%018lx",
                 (unsigned)(tx_slot & 0xFF),
                 (unsigned long)(g_active ? g_active->gen_seq : 0));
        /* 8 + 24 = 32 位 hex，snprintf 已把 NUL 写在 generation[32]；
         * 不要再覆盖 generation[31]，否则又变成 31 位，Pi 的 hex128 会整条拒收。 */
        // p0-control-v1 §4.2：schema / key_id / boot_id / session_id / slot_id /
        // binding_generation 都是 attach/detach/status 的必需字段。
        // 只注入 bridge_id + boot_id4 时，Pi 侧 PbrControl::validate 会判
        // INVALID_MESSAGE 并静默丢弃整条事件 —— 表现为「桥板一直在发 attach，
        // Pi 一直显示模块未接入」（实测）。boot_id 必须是 32 hex：前 8 位
        // 保持 boot_id4，后面补零。
        // 电量等事件自身已经带 uptime_ms：再注入一次会变成重复键，
        // Pi 端的 payloadAcceptable 会整帧拒收（实测 battery 就是这样丢的）。
        // 所有逻辑事件都在这里分配唯一 event_id：link 事件、rfid_card、
        // rfid_status 共用同一个计数，避免 Pi 端按 event_id 去重时误判重复。
        const uint32_t event_id = pbr_next_event_id();
        int written;
        if (strstr(json, "\"uptime_ms\"") != NULL) {
            written = snprintf(with_id, sizeof(with_id),
                               "{\"schema\":\"p0-control-v1\",\"event_id\":%lu,"
                               "\"bridge_id\":\"%s\","
                               "\"key_id\":\"%02x\",\"boot_id\":\"%s\","
                               "\"session_id\":\"%s\",\"binding_generation\":\"%s\","
                               "\"slot_id\":%d,\"ttl_ms\":3000,%s",
                               (unsigned long)event_id,
                               bridge_id, (unsigned)pbr_secure_key_id(), boot_id,
                               session_id, generation, tx_slot, json + 1);
        } else {
            written = snprintf(with_id, sizeof(with_id),
                               "{\"schema\":\"p0-control-v1\",\"event_id\":%lu,"
                               "\"bridge_id\":\"%s\","
                               "\"key_id\":\"%02x\",\"boot_id\":\"%s\","
                               "\"session_id\":\"%s\",\"binding_generation\":\"%s\","
                               "\"slot_id\":%d,\"ttl_ms\":3000,\"uptime_ms\":%lld,%s",
                               (unsigned long)event_id,
                               bridge_id, (unsigned)pbr_secure_key_id(), boot_id,
                               session_id, generation, tx_slot,
                               (long long)(esp_timer_get_time() / 1000), json + 1);
        }
        if (written <= 0 || (size_t)written >= sizeof(with_id)) return false;
        if (strstr(json, "\"event\":\"attach\"") != NULL) {
            ESP_LOGI(TAG, "attach tx generation=%s slot=%d gen_seq=%lu",
                     generation, tx_slot,
                     (unsigned long)(g_active ? g_active->gen_seq : 0));
        }
        payload_json = with_id;
    }
    uint8_t wrapped[PBRIDGE_MAX_PAYLOAD];
    const size_t wrapped_len = pbr_secure_wrap_tx(kind, (const uint8_t *)payload_json,
                                                  strlen(payload_json), wrapped,
                                                  sizeof(wrapped));
    if (wrapped_len == 0) return false;
    return pbr_send_frame_raw(kind, wrapped, wrapped_len);
}

/* 逐段拼接 JSON：可选字段「有才追加」，避免为每种产品写一条 snprintf。
 * 返回 false 表示越界（调用方负责丢掉整帧，不发半截载荷）。 */
static bool pbr_json_append(char *json, size_t cap, size_t *used, const char *fmt, ...)
{
    if (*used >= cap) return false;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(json + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *used) return false;
    *used += (size_t)n;
    return true;
}

static bool pbr_send_link_event(bool attached, uint8_t module_id)
{
    /* 未完成 PBR 安全握手前不要往串口塞业务帧：桥板重启后 Pi 端要重新 hello，
     * 每 3 秒一条未加密 attach 会挤占控制通道，实测把 PBR 握手拖到超时
     * （Pi 端日志：PBR handshake failed: timeout）。 */
    if (!pbr_secure_authenticated()) return false;
    // 1024：attach 载荷带 module_config（含 BLE/LAN 上报字段）与可选透传字段，留足余量。
    char json[1024];
    // event_id 由 pbr_send_frame() 在认证信封里统一注入（link/RFID 事件共用
    // 一个分配器）。这里不要再拼 event_id，避免重复键或与 RFID 事件撞号。
    if (attached) {
        if (!s_module_config_valid) return false;
        // 指纹随 module_config 透传给 Pi：LAN 走 TLS 后它靠这个值做证书固定。
        // 模块没给（旧固件）时留空，Pi 侧按「未登记」拒绝，不伪造。
        char pin_field[96];
        if (s_module_pin_sha256[0])
            snprintf(pin_field, sizeof(pin_field), ",\"pin_sha256\":\"%s\"", s_module_pin_sha256);
        else
            pin_field[0] = '\0';
        // 设计 §3.1：module_uid 可选。握手没拿到 MAC / 哈希失败时留空，
        // 主机按"旧桥板/无指纹"完全退化为现行为——绝不发全零或占位值。
        // 64：",\"module_uid\":\"" (16) + 32 hex + 引号与 NUL，48 装不下。
        char uid_field[64];
        uid_field[0] = '\0';
        if (s_module_identity_valid) {
            char uid[33];
            if (pbridge_module_uid(s_module_mac, s_module_type, uid))
                snprintf(uid_field, sizeof(uid_field), ",\"module_uid\":\"%s\"", uid);
        }

        /* 统一构造，不按产品分支：模块自报什么就写什么。
         * 身份三元组（module_id / module_instance / 配置项）全部来自对端，
         * 桥板只在模块没提供时回退到自己的编译期配置。 */
        const unsigned peer_id = (unsigned)s_peer_module_id > 1
                                     ? (unsigned)s_peer_module_id
                                     : (unsigned)module_id;
        /* 实例名必须是模块自报的原值，不能加槽号后缀。
         * Pi 会把 module_instance 原样写进 session_open 帧，而模块固件用 strcmp
         * 逐字校验它（module_data_service.c 的 "reject ... protocol identity" 分支）。
         * 带后缀时模块静默丢弃 session_open，表现为 TLS 握手成功、TCP 被模块关掉、
         * Pi 永远等不到 session_ready —— 也就是界面上卡在「正在连接」。
         * 槽位区分改用独立字段 slot，由 Pi 端自行决定如何消歧。 */
        const char *instance = s_module_has_instance ? s_module_instance : PBRIDGE_INSTANCE;
        const unsigned slot_id = g_active ? (unsigned)g_active->slot_id : 0u;
        /* Pi 的槽位路由要求 attach 带 device_id：同一槽换设备靠它区分。
         * 优先用模块指纹（module_uid），旧模块没有指纹时退回实例名。 */
        char device_id[65];
        device_id[0] = '\0';
        if (s_module_identity_valid) {
            char uid[33];
            if (pbridge_module_uid(s_module_mac, s_module_type, uid)) {
                strlcpy(device_id, uid, sizeof(device_id));
            }
        }
        if (!device_id[0]) strlcpy(device_id, instance, sizeof(device_id));
        size_t used = 0;
        bool ok = pbr_json_append(json, sizeof(json), &used,
                    "{\"event\":\"attach\",\"module_id\":%u,"
                    "\"module_instance\":\"%s\",\"device_id\":\"%s\",\"slot\":%u,"
                    "\"module_config\":{"
                    "\"schema\":\"module-transport-v1\",\"transport_mode\":\"%s\","
                    "\"package_transport\":\"%s\"",
                    peer_id, instance, device_id, slot_id,
                    s_module_transport_mode, s_module_package_transport);
        if (ok && s_module_has_boot_id)
            ok = pbr_json_append(json, sizeof(json), &used,
                                 ",\"boot_id\":\"%s\"", s_module_boot_id);
        if (ok && s_module_has_ble_name)
            ok = pbr_json_append(json, sizeof(json), &used,
                                 ",\"ble_name\":\"%s\"", s_module_ble_name);
        if (ok && s_module_has_ble_address)
            ok = pbr_json_append(json, sizeof(json), &used,
                                 ",\"ble_address\":\"%s\"", s_module_ble_address);
        if (ok && s_module_has_ble_key_ready)
            ok = pbr_json_append(json, sizeof(json), &used,
                                 ",\"ble_key_ready\":%s",
                                 s_module_ble_key_ready ? "true" : "false");
        if (ok && s_module_has_lan_address)
            ok = pbr_json_append(json, sizeof(json), &used,
                                 ",\"lan_address\":\"%s\"", s_module_lan_address);
        if (ok && s_module_has_lan_port)
            ok = pbr_json_append(json, sizeof(json), &used,
                                 ",\"lan_port\":%d", s_module_lan_port);
        if (ok && s_module_has_package_available)
            ok = pbr_json_append(json, sizeof(json), &used,
                                 ",\"package_available\":%s",
                                 s_module_package_available ? "true" : "false");
        /* pin_sha256 属于 module_config；module_uid 是事件顶层字段（Pi 只在顶层
         * 读取并校验 32 hex）。旧写法把 uid_field 也拼进 module_config，导致 Pi
         * 一直报 module_uid missing，设备绑定退化成按实例名派生。 */
        if (ok)
            ok = pbr_json_append(json, sizeof(json), &used, "%s}%s}", pin_field, uid_field);
        if (!ok) return false;
        ESP_LOGI(TAG, "link event attach module=0x%02X instance=%s len=%u authenticated=%d",
                 peer_id, instance, (unsigned)used, (int)pbr_secure_authenticated());
        /* 代次只在「真正重新建立连接」时递增（WIRED 上升沿，以及 detach 成功
         * 发出后为下一次插入预备），见 pump_slot。这里不每次 attach 都换代次：
         * 周期性 announce 每 3 秒一轮，若每轮都换代次，Pi 端会以为是一个全新会话，
         * lane gate 每 3 秒失效一次，业务数据被反复判
         * 「target lane not re-authenticated」，表现为 TRANSPORT_SECURITY_REQUIRED 刷屏。 */
        return pbr_send_frame(1, json);
    }

    {
        const unsigned peer_id = (unsigned)s_peer_module_id > 1
                                     ? (unsigned)s_peer_module_id
                                     : (unsigned)module_id;
        /* detach 的实例名必须与 attach 完全一致，否则 Pi 端找不到要关闭的会话。 */
        const char *instance = s_module_has_instance ? s_module_instance : PBRIDGE_INSTANCE;
        const unsigned slot_id = g_active ? (unsigned)g_active->slot_id : 0u;
        const int n = snprintf(json, sizeof(json),
            "{\"event\":\"detach\",\"module_id\":%u,"
            "\"module_instance\":\"%s\",\"slot\":%u}",
            peer_id, instance, slot_id);
        if (n <= 0 || (size_t)n >= sizeof(json)) return false;
        ESP_LOGI(TAG, "link event detach module=0x%02X instance=%s len=%d authenticated=%d",
                 peer_id, instance, n, (int)pbr_secure_authenticated());
        /* 代次由"WIRED 建立"边沿递增（见 pump_slot），不在这里加：
         * detach 帧可能因为认证未就绪或串口忙而发不出去，那样计数器就不前进。 */
        return pbr_send_frame(1, json);
    }
}
#pragma GCC diagnostic pop

/* 控制面命令在主循环 pump 之前处理，此时 g_active 可能是 NULL（刚启动）或
 * 上一轮残留的槽 1。直接读 s_contact_attached 会踩空指针，也会永远回报槽 1 的状态。
 * 这里按"任一槽有接触"聚合回答。 */
static bool bridge_any_slot_attached(void)
{
    for (int i = 0; i < BRIDGE_SLOT_COUNT; ++i) {
        if (g_slots[i].contact_attached) return true;
    }
    return false;
}

static void pbr_handle_command(const uint8_t *payload, size_t length, uint32_t sequence)
{
    // Diagnostic commands are small. Bound parser recursion independently of
    // the framing limit so deeply nested JSON cannot exhaust the service stack.
    if (!length || length > 256 || memchr(payload, '\0', length)) return;
    unsigned depth = 0;
    bool quoted = false, escaped = false;
    for (size_t i = 0; i < length; ++i) {
        const char ch = (char)payload[i];
        if (quoted) {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') quoted = false;
        } else if (ch == '"') quoted = true;
        else if (ch == '{' || ch == '[') { if (++depth > 8) return; }
        else if (ch == '}' || ch == ']') { if (!depth) return; --depth; }
    }
    char text[257];
    memcpy(text, payload, length); text[length] = '\0';
    cJSON *object = cJSON_ParseWithLengthOpts(text, length + 1, NULL, true);
    if (!cJSON_IsObject(object)) {
        cJSON_Delete(object);
        (void)pbr_send_frame(3, "invalid control JSON"); return;
    }
    const cJSON *command = cJSON_GetObjectItemCaseSensitive(object, "command");
    const bool ping = (cJSON_IsString(command) && !strcmp(command->valuestring, "ping")) ||
                      (cJSON_IsNumber(command) && command->valuedouble == 1);
    const bool status = cJSON_IsString(command) && !strcmp(command->valuestring, "status");
    const bool rfid_key = cJSON_IsString(command) && !strcmp(command->valuestring, "rfid_key");
    const bool rfid_key_clear = cJSON_IsString(command) &&
                                !strcmp(command->valuestring, "rfid_key_clear");
    if (rfid_key || rfid_key_clear) {
        /* UID 索引密钥只接受已认证的 PBR 会话帧：pbr_handle_command 可能在旧明文
         * 诊断路径被调用，因此这里必须再显式检查 s_authenticated。密钥永不回显、
         * 不写日志、不进 NVS。 */
        if (rfid_key && !pbr_secure_authenticated()) {
            (void)pbr_send_frame(3, "authentication required");
        } else if (rfid_key) {
            const cJSON *key = cJSON_GetObjectItemCaseSensitive(object, "key");
            if (!cJSON_IsString(key) || !rfid_service_set_key_hex(key->valuestring))
                (void)pbr_send_frame(3, "invalid rfid key");
        } else {
            rfid_service_clear_key();
        }
        cJSON_Delete(object);
        return;
    }
    if (ping || status) {
        char reply[768];
        char battery[96];
        const rfid_status_t rfid = rfid_service_status();
        /* A missing gauge yields {"valid":false}; never a fabricated 0 %. */
        (void)max17043_json(battery, sizeof(battery));
        snprintf(reply, sizeof(reply),
                 "{\"event\":\"%s\",\"request_sequence\":%lu,\"attached\":%s,\"module_id\":%u,"
                 "\"battery\":%s,"
                 "\"rfid\":{\"enabled\":%s,\"online\":%s,\"version\":%u,\"reports\":%lu,"
                 "\"read_errors\":%lu,\"tx_failures\":%lu,\"last_error\":%d,"
                 "\"key_ready\":%s}}",
                 ping ? "pong" : "bridge_status", (unsigned long)sequence,
                 bridge_any_slot_attached() ? "true" : "false", PBRIDGE_MODULE_ID,
                 battery,
                 rfid.enabled ? "true" : "false", rfid.online ? "true" : "false",
                 rfid.version, (unsigned long)rfid.reports, (unsigned long)rfid.read_errors,
                 (unsigned long)rfid.tx_failures, (int)rfid.last_error,
                 rfid.key_ready ? "true" : "false");
        (void)pbr_send_frame(1, reply);
    } else {
        // Do not silently accept business commands or firmware/network writes.
        (void)pbr_send_frame(3, "unsupported control command");
    }
    cJSON_Delete(object);
}

static void pbr_poll_control(void)
{
    const int64_t now = esp_timer_get_time();
    // Expire a stalled frame even when there are no newly received bytes.
    if (s_control_partial_since && now - s_control_partial_since >= 1000000) {
        s_control_rx_length = 0; s_control_partial_since = 0;
    }
    uint8_t input[256];
    const int count = uart_read_bytes(PBRIDGE_UART, input, sizeof(input), 0);
    if (count > 0) {
        if (s_control_rx_length + (size_t)count > sizeof(s_control_rx)) {
            s_control_rx_length = 0; s_control_partial_since = 0;
        }
        if (!s_control_rx_length) s_control_partial_since = now;
        memcpy(s_control_rx + s_control_rx_length, input, (size_t)count);
        s_control_rx_length += (size_t)count;
    }
    while (s_control_rx_length >= 4) {
        if (memcmp(s_control_rx, "PBR1", 4) != 0) {
            memmove(s_control_rx, s_control_rx + 1, --s_control_rx_length);
            continue;
        }
        if (s_control_rx_length < 14) break;
        const uint16_t length = (uint16_t)s_control_rx[10] | ((uint16_t)s_control_rx[11] << 8);
        if (length > PBRIDGE_MAX_PAYLOAD || s_control_rx[4] != 0 || s_control_rx[5] != 2) {
            memmove(s_control_rx, s_control_rx + 1, --s_control_rx_length);
            continue;
        }
        const size_t total = 14 + length;
        if (s_control_rx_length < total) break;
        const uint16_t checksum = (uint16_t)s_control_rx[12 + length] | ((uint16_t)s_control_rx[13 + length] << 8);
        if (pbr_crc16(s_control_rx + 4, 8 + length) != checksum) {
            memmove(s_control_rx, s_control_rx + 1, --s_control_rx_length);
            continue;
        }
        const uint32_t sequence = (uint32_t)s_control_rx[6] | ((uint32_t)s_control_rx[7] << 8) |
            ((uint32_t)s_control_rx[8] << 16) | ((uint32_t)s_control_rx[9] << 24);
        const uint32_t distance = sequence - s_control_sequence;
        if (sequence && (!s_have_control_sequence || (distance && distance < 0x80000000u))) {
            s_control_sequence = sequence; s_have_control_sequence = true;
            /* 先让 PBR secure 层处理：握手帧 / AEAD 业务帧 / 旧明文帧。 */
            const uint8_t *secure_plain = NULL;
            size_t secure_plain_len = 0;
            uint8_t secure_reply[PBRIDGE_MAX_PAYLOAD];
            size_t secure_reply_len = 0;
            const int secure = pbr_secure_handle_pi_frame(
                2, s_control_rx + 12, length, &secure_plain, &secure_plain_len,
                secure_reply, sizeof(secure_reply), &secure_reply_len);
            if (secure == 1) {
                s_last_secure_frame_us = esp_timer_get_time();
                if (secure_reply_len)
                    pbr_send_frame_raw(1, secure_reply, secure_reply_len);
                if (secure_plain && secure_plain_len)
                    pbr_handle_command(secure_plain, secure_plain_len, sequence);
            } else if (secure == 0) {
                pbr_handle_command(s_control_rx + 12, length, sequence);
            }
        }
        memmove(s_control_rx, s_control_rx + total, s_control_rx_length - total);
        s_control_rx_length -= total;
        s_control_partial_since = s_control_rx_length ? now : 0;
    }
    if (!s_control_rx_length) s_control_partial_since = 0;
}

static void pbr_init(void)
{
    s_pbr_tx_mutex = xSemaphoreCreateMutex();
    if (!s_pbr_tx_mutex) abort();
    const uart_config_t config = {
        .baud_rate = PBRIDGE_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(PBRIDGE_UART, 2048, 2048, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(PBRIDGE_UART, &config));
    ESP_ERROR_CHECK(uart_set_pin(PBRIDGE_UART, PBRIDGE_TX_GPIO, PBRIDGE_RX_GPIO,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "erase NVS failed");
        err = nvs_flash_init();
    }
    return err;
}

static const char *flow_state_label(linkit_flow_state_t s)
{
    switch (s) {
    case LINKIT_FLOW_S0_DISCONNECTED:        return "S0_DISCONNECTED";
    case LINKIT_FLOW_S1_ATTACH_DETECT:       return "S1_ATTACH_DETECT";
    case LINKIT_FLOW_S2_LOW_SPEED_HANDSHAKE: return "S2_HANDSHAKING";
    case LINKIT_FLOW_S3_HIGH_SPEED_SWITCH:   return "S3_HIGH_SPEED";
    case LINKIT_FLOW_S4_DUAL_MODE_RUNTIME:   return "S4_WIRED";
    case LINKIT_FLOW_S5_LINK_RECOVERY:       return "S5_RECOVERY";
    default:                                 return "UNKNOWN";
    }
}

/* 单个模块槽的泵：握手推进、收帧、配置透传、接入/拔出上报。
 * 调用前由外层设置 g_active，所有 s_* 宏都指向该槽。 */
static void pump_slot(bridge_slot_t *slot)
{
    if (slot == NULL || slot->ctx == NULL) return;
    g_active = slot;
    linkit_ctx_t *ctx = slot->ctx;

    ESP_ERROR_CHECK_WITHOUT_ABORT(linkit_ctx_poll(ctx, 0));

    linkit_rx_frame_t rx;
    esp_err_t read_rc;
    while ((read_rc = linkit_ctx_read_frame(ctx, &rx, 0)) == ESP_OK) {
        ESP_LOGI(TAG, "slot%d rx frame module=0x%02X msg=%u flags=0x%02X cmd=0x%02X len=%u",
                 slot->slot_id, rx.frame.module_id, rx.frame.msg_type, rx.frame.flags,
                 rx.frame.cmd_id, rx.frame.payload_len);
        if (rx.frame.module_id > 1) s_peer_module_id = rx.frame.module_id;
        if (rx.frame.cmd_id == POGO_CMD_MODULE_CONFIG &&
            rx.frame.payload_len > 0 && rx.frame.payload_len < 768 &&
            !memchr(rx.payload, '\0', rx.frame.payload_len)) {
            char config_text[768];
            memcpy(config_text, rx.payload, rx.frame.payload_len);
            config_text[rx.frame.payload_len] = '\0';
            cJSON *config = cJSON_ParseWithLength(config_text, rx.frame.payload_len);
            const cJSON *schema = cJSON_GetObjectItemCaseSensitive(config, "schema");
            const cJSON *mode = cJSON_GetObjectItemCaseSensitive(config, "transport_mode");
            const cJSON *package = cJSON_GetObjectItemCaseSensitive(config, "package_transport");
            const cJSON *pin = cJSON_GetObjectItemCaseSensitive(config, "pin_sha256");
            const bool valid = cJSON_IsObject(config) && cJSON_IsString(schema) &&
                strcmp(schema->valuestring, "module-transport-v1") == 0 &&
                cJSON_IsString(mode) && valid_transport_mode(mode->valuestring) &&
                cJSON_IsString(package) &&
                (!strcmp(package->valuestring, "data") ||
                 !strcmp(package->valuestring, "hotspot_lan") ||
                 !strcmp(package->valuestring, "http"));
            const cJSON *cfg_instance = cJSON_GetObjectItemCaseSensitive(config, "module_instance");
            const cJSON *pkg_available = cJSON_GetObjectItemCaseSensitive(config, "package_available");
            const cJSON *boot_id = cJSON_GetObjectItemCaseSensitive(config, "boot_id");
            const cJSON *ble_name = cJSON_GetObjectItemCaseSensitive(config, "ble_name");
            const cJSON *ble_address = cJSON_GetObjectItemCaseSensitive(config, "ble_address");
            const cJSON *ble_key_ready = cJSON_GetObjectItemCaseSensitive(config, "ble_key_ready");
            const cJSON *lan_address = cJSON_GetObjectItemCaseSensitive(config, "lan_address");
            const cJSON *lan_port = cJSON_GetObjectItemCaseSensitive(config, "lan_port");
            const bool instance_ok = !cfg_instance
                || (cJSON_IsString(cfg_instance)
                    && valid_module_ident(cfg_instance->valuestring, sizeof(s_module_instance)));
            const bool boot_id_ok = !boot_id
                || (cJSON_IsString(boot_id) && valid_hex32(boot_id->valuestring));
            const bool ble_name_ok = !ble_name
                || (cJSON_IsString(ble_name)
                    && valid_json_text(ble_name->valuestring, sizeof(s_module_ble_name)));
            const bool ble_address_ok = !ble_address
                || (cJSON_IsString(ble_address) && valid_ble_address(ble_address->valuestring));
            const bool ble_key_ready_ok = !ble_key_ready || cJSON_IsBool(ble_key_ready);
            const bool lan_address_ok = !lan_address
                || (cJSON_IsString(lan_address)
                    && valid_module_ident(lan_address->valuestring, sizeof(s_module_lan_address)));
            bool lan_port_ok = true;
            int lan_port_value = 0;
            if (lan_port) {
                lan_port_ok = cJSON_IsNumber(lan_port)
                    && lan_port->valuedouble >= 1.0 && lan_port->valuedouble <= 65535.0
                    && lan_port->valuedouble == (double)(int)lan_port->valuedouble;
                if (lan_port_ok) lan_port_value = (int)lan_port->valuedouble;
            }
            const bool pkg_available_ok = !pkg_available || cJSON_IsBool(pkg_available);
            if (valid && instance_ok && boot_id_ok && ble_name_ok && ble_address_ok &&
                ble_key_ready_ok && lan_address_ok && lan_port_ok && pkg_available_ok) {
                s_module_has_instance = cfg_instance != NULL;
                if (s_module_has_instance)
                    strlcpy(s_module_instance, cfg_instance->valuestring,
                            sizeof(s_module_instance));
                s_module_has_boot_id = boot_id != NULL;
                if (s_module_has_boot_id)
                    strlcpy(s_module_boot_id, boot_id->valuestring, sizeof(s_module_boot_id));
                s_module_has_ble_name = ble_name != NULL;
                if (s_module_has_ble_name)
                    strlcpy(s_module_ble_name, ble_name->valuestring, sizeof(s_module_ble_name));
                s_module_has_ble_address = ble_address != NULL;
                if (s_module_has_ble_address)
                    strlcpy(s_module_ble_address, ble_address->valuestring, sizeof(s_module_ble_address));
                s_module_has_ble_key_ready = ble_key_ready != NULL;
                s_module_ble_key_ready = cJSON_IsTrue(ble_key_ready);
                s_module_has_lan_address = lan_address != NULL;
                if (s_module_has_lan_address)
                    strlcpy(s_module_lan_address, lan_address->valuestring, sizeof(s_module_lan_address));
                s_module_has_lan_port = lan_port != NULL;
                s_module_lan_port = lan_port_value;
                s_module_has_package_available = pkg_available != NULL;
                s_module_package_available = cJSON_IsTrue(pkg_available);
                strlcpy(s_module_transport_mode, mode->valuestring, sizeof(s_module_transport_mode));
                strlcpy(s_module_package_transport, package->valuestring, sizeof(s_module_package_transport));
                if (cJSON_IsString(pin) && strlen(pin->valuestring) == 64) {
                    strlcpy(s_module_pin_sha256, pin->valuestring, sizeof(s_module_pin_sha256));
                } else {
                    s_module_pin_sha256[0] = '\0';
                }
                s_module_config_valid = true;
                ESP_LOGI(TAG, "slot%d module transport config accepted mode=%s package=%s pin=%s instance=%s ble=%s lan=%s:%d",
                         slot->slot_id, s_module_transport_mode, s_module_package_transport,
                         s_module_pin_sha256[0] ? s_module_pin_sha256 : "(none)",
                         s_module_has_instance ? s_module_instance : "(none)",
                         s_module_has_ble_address ? s_module_ble_address : "(none)",
                         s_module_has_lan_address ? s_module_lan_address : "(none)",
                         s_module_has_lan_port ? s_module_lan_port : 0);
            } else {
                s_module_config_valid = false;
                s_module_pin_sha256[0] = '\0';
                s_module_has_instance = false;
                s_module_instance[0] = '\0';
                s_module_has_boot_id = false;
                s_module_boot_id[0] = '\0';
                s_module_has_ble_name = false;
                s_module_ble_name[0] = '\0';
                s_module_has_ble_address = false;
                s_module_ble_address[0] = '\0';
                s_module_has_ble_key_ready = false;
                s_module_ble_key_ready = false;
                s_module_has_lan_address = false;
                s_module_lan_address[0] = '\0';
                s_module_has_lan_port = false;
                s_module_lan_port = 0;
                s_module_has_package_available = false;
                s_module_package_available = false;
                ESP_LOGW(TAG, "slot%d reject invalid module transport configuration frame", slot->slot_id);
                (void)pbr_send_frame(3, "invalid module transport configuration");
            }
            cJSON_Delete(config);
        }
    }
    if (read_rc != ESP_ERR_TIMEOUT && read_rc != ESP_ERR_LINKIT_NO_DATA) {
        ESP_LOGW(TAG, "slot%d linkit_read_frame rc=%s", slot->slot_id, esp_err_to_name(read_rc));
    }

    const linkit_state_t linkit_state = linkit_ctx_get_state(ctx);
    if (linkit_state != slot->last_linkit_state) {
        if (linkit_state == LINKIT_STATE_WIRED && slot->last_linkit_state != LINKIT_STATE_WIRED) {
            /* 每次链路真正建立都换一个绑定代次，让新插入/重握手的 attach
             * 不会复用上一轮的代次。detach 帧使用发出时的当前绑定代次，
             * 发出成功后才再递增（见 pump_slot 的 detach 分支）。 */
            slot->gen_seq++;
            ESP_LOGI(TAG, "slot%d wired established, binding gen_seq=%lu",
                     slot->slot_id, (unsigned long)slot->gen_seq);
        }
        if (linkit_state != LINKIT_STATE_WIRED && s_module_config_valid) {
            ESP_LOGI(TAG, "slot%d LinkIt left wired state; discard cached module transport config", slot->slot_id);
            s_module_config_valid = false;
            s_module_pin_sha256[0] = '\0';
        }
        slot->last_linkit_state = linkit_state;
    }

    if (linkit_state == LINKIT_STATE_WIRED) {
        TickType_t now = xTaskGetTickCount();
        if ((now - slot->last_hb_tick) >= pdMS_TO_TICKS(POGO_HEARTBEAT_MS)) {
            slot->last_hb_tick = now;
            linkit_frame_t hb = {
                .module_id   = POGO_HOST_MODULE_ID,
                .msg_type    = LINKIT_MSG_STREAM,
                .flags       = LINKIT_FLAG_NONE,
                .cmd_id      = POGO_CMD_KEEPALIVE,
                .seq         = 0,
                .payload     = NULL,
                .payload_len = 0,
            };
            (void)linkit_ctx_write_frame(ctx, &hb, 0);
        }
    }

    linkit_link_status_t status = {0};
    const bool status_valid = linkit_ctx_get_link_status(ctx, &status) == ESP_OK;
    const bool linkit_wired = status_valid
        && status.wired_state == LINKIT_FLOW_S4_DUAL_MODE_RUNTIME;
    const bool det_low = gpio_get_level((gpio_num_t)ctx->config.det.gpio_num) == 0;
    /* 接触判定以 DET 为唯一权威：DET 配了内部上拉，模块拔掉必然读高。
     * 原来写的是 det_low || linkit_wired，两个条件互相支撑 —— WIRED 状态不退，
     * contact_present 就恒为 true，下面 detach 分支的 !contact_present 永远不成立，
     * Pi 端因此一直显示"已连接"。linkit_wired 现在只给"DET 线没接/接触不良
     * （从未读到过低电平）"的板子兜底，避免那类板子彻底无法识别模块。 */
    const bool contact_present = det_low || (linkit_wired && !ctx->det_ever_low);
    if (status_valid) {
        bool mac_nonzero = false;
        for (size_t i = 0; i < sizeof(s_module_mac); ++i)
            if (status.peer_mac[i]) { mac_nonzero = true; break; }
        if (mac_nonzero) {
            memcpy(s_module_mac, status.peer_mac, sizeof(s_module_mac));
            memset(s_module_type, 0, sizeof(s_module_type));
            strncpy(s_module_type, status.module_type, sizeof(s_module_type) - 1);
            s_module_identity_valid = true;
        } else {
            s_module_identity_valid = false;
        }
    }
    const bool attached = contact_present && (slot->pbr_attached || linkit_wired);
    const TickType_t pbr_now = xTaskGetTickCount();
    if (contact_present) slot->removal_since = 0;
    else if (!slot->removal_since) slot->removal_since = pbr_now;
    if (!contact_present) {
        s_module_config_valid = false;
        s_module_pin_sha256[0] = '\0';
        s_module_identity_valid = false;
    }
    const bool auth_now = pbr_secure_authenticated();
    /* 必须等模块身份就绪再发 attach：attach 的 device_id 优先用模块指纹，
     * 指纹没就绪时会退回 instance。若先用 instance 发一条、握手完成后再用指纹发一条，
     * 同一槽同一 generation 的 device_id 变了，Pi 的 SlotRouter 会把旧代次 retire 掉，
     * 之后所有 attach 都被判 STALE_GENERATION 全拒（实测日志确认）。 */
    if (auth_now && !slot->last_authenticated && contact_present && s_module_identity_valid) {
        if (pbr_send_link_event(true, slot->pbr_module_id)) {
            slot->pbr_attached = true; s_contact_attached = true;
            slot->last_pbr_announce_tick = pbr_now;
            ESP_LOGI(TAG, "slot%d re-announce attach after handshake", slot->slot_id);
        }
    }
    slot->last_authenticated = auth_now;
    if (attached && s_module_identity_valid && (!slot->pbr_attached ||
        (pbr_now - slot->last_pbr_announce_tick) >= pdMS_TO_TICKS(PBRIDGE_ANNOUNCE_MS))) {
        slot->pbr_module_id = (s_peer_module_id > 1) ? s_peer_module_id : PBRIDGE_MODULE_ID;
        if (pbr_send_link_event(true, slot->pbr_module_id)) {
            slot->pbr_attached = true; s_contact_attached = true;
            slot->last_pbr_announce_tick = pbr_now;
        }
    } else if (!contact_present && slot->pbr_attached &&
               (pbr_now - slot->removal_since) >= pdMS_TO_TICKS(100)) {
        if (pbr_send_link_event(false, slot->pbr_module_id)) {
            slot->pbr_attached = false; s_contact_attached = false;
            // detach 已经用当前绑定代次发出；现在才为下一次插入准备新代次。
            slot->gen_seq++;
            ESP_LOGI(TAG, "slot%d detach sent, next binding gen_seq=%lu",
                     slot->slot_id, (unsigned long)slot->gen_seq);
        }
    }

    TickType_t now_tick = xTaskGetTickCount();
    if ((now_tick - slot->last_log_tick) < pdMS_TO_TICKS(2000)) return;
    slot->last_log_tick = now_tick;

    ESP_LOGI(TAG, "slot%d state: DET=%d contact=%d attached=%d config_valid=%d auth=%d",
             slot->slot_id, (int)gpio_get_level((gpio_num_t)ctx->config.det.gpio_num),
             (int)contact_present, (int)slot->pbr_attached, (int)s_module_config_valid,
             (int)pbr_secure_authenticated());
    linkit_link_status_t st = {0};
    if (linkit_ctx_get_link_status(ctx, &st) != ESP_OK) {
        ESP_LOGW(TAG, "slot%d [LINK] status unavailable", slot->slot_id);
        return;
    }
    if (st.wired_state == LINKIT_FLOW_S4_DUAL_MODE_RUNTIME) {
        if (!slot->logged_wired) {
            ESP_LOGI(TAG, "slot%d ==== HANDSHAKE OK -> WIRED ====", slot->slot_id);
            slot->logged_wired = true;
        }
        ESP_LOGI(TAG, "slot%d [LINK] %s peer=%02X:%02X:%02X:%02X:%02X:%02X type=%s id=0x%02X mtu=%u",
                 slot->slot_id, flow_state_label(st.wired_state),
                 st.peer_mac[0], st.peer_mac[1], st.peer_mac[2],
                 st.peer_mac[3], st.peer_mac[4], st.peer_mac[5],
                 st.module_type, st.module_id, st.active_mtu);
    } else if (st.wired_state != slot->last_wired) {
        ESP_LOGW(TAG, "slot%d [LINK] %s -> %s  waiting for handshake", slot->slot_id,
                 flow_state_label(slot->last_wired), flow_state_label(st.wired_state));
        slot->logged_wired = false;
    }
    slot->last_wired = st.wired_state;
}

/* RFID 事件只在已认证的 PBR 会话内发出：桥板没拿到密钥、或 PBR 会话还没
 * 完成握手时，绝不把刷卡事件以明文塞进串口。 */
static bool rfid_send_authenticated(uint8_t kind, const char *json)
{
    if (!pbr_secure_authenticated()) return false;
    return pbr_send_frame(kind, json);
}

static void linkit_task(void *arg)
{
    (void)arg;
    TickType_t last_battery_tick = 0;
    TickType_t last_rfid_status_tick = 0;
    TickType_t last_det_tick = 0;
    int last_det[BRIDGE_SLOT_COUNT];
    for (int i = 0; i < BRIDGE_SLOT_COUNT; ++i) last_det[i] = -1;

    ESP_LOGI(TAG, "LinkIt host pump started for %d slots", BRIDGE_SLOT_COUNT);

    while (true) {
        pbr_poll_control();

        /* 宿主失联（进程崩溃/串口被拔）时，桥板收不到 rfid_key_clear；用已认证
         * 宿主帧的空闲超时兜底清掉 RAM 中的 UID 索引密钥。正常会话里宿主每
         * 20 s 重发一次 rfid_key，远短于这个窗口。 */
        if (rfid_service_key_ready() && pbr_secure_authenticated() &&
            s_last_secure_frame_us > 0 &&
            esp_timer_get_time() - s_last_secure_frame_us > PBRIDGE_RFID_KEY_IDLE_US) {
            rfid_service_clear_key();
            ESP_LOGW(TAG, "rfid key cleared: no authenticated host frame for %lld s",
                     (long long)(PBRIDGE_RFID_KEY_IDLE_US / 1000000LL));
        }

        const TickType_t det_now = xTaskGetTickCount();
        if (det_now - last_det_tick >= pdMS_TO_TICKS(1000)) {
            last_det_tick = det_now;
            for (int i = 0; i < BRIDGE_SLOT_COUNT; ++i) {
                if (g_slots[i].ctx == NULL) continue;
                const int det = gpio_get_level((gpio_num_t)g_slots[i].ctx->config.det.gpio_num);
                if (det != last_det[i]) {
                    last_det[i] = det;
                    ESP_LOGI(TAG, "slot%d DET: GPIO%d level=%d (%s)", i,
                             g_slots[i].ctx->config.det.gpio_num, det,
                             det == 0 ? "模块已插入" : "未插入");
                }
            }
        }

        for (int i = 0; i < BRIDGE_SLOT_COUNT; ++i) pump_slot(&g_slots[i]);

        const TickType_t battery_now = xTaskGetTickCount();
        if ((battery_now - last_battery_tick) >= pdMS_TO_TICKS(PBRIDGE_BATTERY_MS)) {
            last_battery_tick = battery_now;
            char battery[96];
            char battery_event[192];
            (void)max17043_json(battery, sizeof(battery));
            const int battery_len = snprintf(battery_event, sizeof(battery_event),
                "{\"event\":\"battery\",\"uptime_ms\":%lld,\"battery\":%s}",
                (long long)(esp_timer_get_time() / 1000), battery);
            if (battery_len > 0 && (size_t)battery_len < sizeof(battery_event) &&
                pbr_secure_authenticated()) {
                g_active = &g_slots[0];
                (void)pbr_send_frame(1, battery_event);
            }
        }

        const TickType_t rfid_now = xTaskGetTickCount();
        if ((rfid_now - last_rfid_status_tick) >= pdMS_TO_TICKS(PBRIDGE_RFID_STATUS_MS)) {
            last_rfid_status_tick = rfid_now;
            char rfid_event[256];
            if (pbr_secure_authenticated() &&
                rfid_service_status_event(rfid_event, sizeof(rfid_event))) {
                g_active = &g_slots[0];
                (void)pbr_send_frame(1, rfid_event);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void app_main(void)
{
    const char *instance = PBRIDGE_INSTANCE;
    if (!instance[0] || strlen(instance) > 64) abort();
    for (const char *p = instance; *p; ++p)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
              (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) abort();
    pbr_init();
    ESP_ERROR_CHECK(init_nvs());

    /* 两个模块槽：各自独立的 linkit 上下文、串口、DET 引脚。 */
    for (int i = 0; i < BRIDGE_SLOT_COUNT; ++i) {
        g_slots[i].slot_id = i;
        g_slots[i].pbr_module_id = PBRIDGE_MODULE_ID;
        linkit_host_config_t cfg = LINKIT_HOST_CONFIG_DEFAULT();
        if (i == 0) {
            cfg.uart.uart_port = POGO_UART_NUM;
            cfg.uart.tx_gpio = POGO_PIN_TX;
            cfg.uart.rx_gpio = POGO_PIN_RX;
            cfg.det.gpio_num = POGO_PIN_DET;
        } else {
            cfg.uart.uart_port = POGO2_UART_NUM;
            cfg.uart.tx_gpio = POGO2_PIN_TX;
            cfg.uart.rx_gpio = POGO2_PIN_RX;
            cfg.det.gpio_num = POGO2_PIN_DET;
        }
        g_slots[i].ctx = linkit_ctx_create(&cfg);
        if (g_slots[i].ctx == NULL) abort();
        ESP_ERROR_CHECK(linkit_ctx_install(g_slots[i].ctx, &cfg));
        ESP_LOGI(TAG, "slot%d ready: uart%d TX=GPIO%d RX=GPIO%d DET=GPIO%d", i,
                 (int)cfg.uart.uart_port, cfg.uart.tx_gpio, cfg.uart.rx_gpio, cfg.det.gpio_num);
    }

    BaseType_t ok = xTaskCreate(linkit_task, "linkit_service",
                                LINKIT_TASK_STACK_BYTES, NULL,
                                LINKIT_TASK_PRIORITY, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create LinkIt service task");
        return;
    }

    ESP_LOGI(TAG, "pogo host ready: slot0 TX=GPIO%d RX=GPIO%d DET=GPIO%d | slot1 TX=GPIO%d RX=GPIO%d DET=GPIO%d",
             POGO_PIN_TX, POGO_PIN_RX, POGO_PIN_DET,
             POGO2_PIN_TX, POGO2_PIN_RX, POGO2_PIN_DET);
    /* The fuel gauge is optional: an unpopulated part must not stop the bridge. */
    ESP_ERROR_CHECK_WITHOUT_ABORT(max17043_start());
    /* PBR secure v1：测试身份；Pi 侧配对公钥后才可能握手成功。 */
    static const pbr_secure_identity_t secure_identity = {
        .key_id = PBR_BRIDGE_KEY_ID,
        .bridge_id = PBR_BRIDGE_ID,
        .priv = k_pbr_bridge_priv,
        .pub = k_pbr_bridge_pub,
    };
    pbr_secure_init(&secure_identity);
    /* PBR 会话结束（新握手/认证丢失）时清掉桥板 RAM 中的 UID 索引密钥；
     * 只有 PBR 认证完成后宿主才会通过加密命令重新下发。 */
    pbr_secure_set_session_reset_callback(rfid_service_clear_key);
    /* Reader absence is recoverable and must never stop the LinkIt service. */
    ESP_ERROR_CHECK_WITHOUT_ABORT(rfid_service_start(rfid_send_authenticated));
}
