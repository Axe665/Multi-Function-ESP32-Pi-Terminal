#include "module_data_ble_gatt.h"
#include "module_data_ble.h"

#include "esp_log.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "store/config/ble_store_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include <string.h>
#include <stdlib.h>

/* NimBLE 的存储配置初始化函数没有在公共头里声明；官方示例同样手工声明。 */
void ble_store_config_init(void);

static const char *TAG = "PI_MODULE_BLE";
static module_data_ble_rx_cb_t s_receive;
static module_data_ble_disconnect_cb_t s_disconnect;
static void *s_context;
static void *s_disconnect_context;
static volatile bool s_disconnect_pending;
static uint16_t s_connection = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_notify_handle;
static uint16_t s_message_id = 1;
static uint8_t s_own_addr_type;
static module_data_ble_reassembler_t s_rx;
static SemaphoreHandle_t s_tx_lock;
typedef struct { uint8_t *payload; size_t length; bool disconnected; } ble_rx_message_t;
static QueueHandle_t s_rx_queue;
static TaskHandle_t s_rx_task;
static SemaphoreHandle_t s_notify_done;
static volatile int s_notify_status;
static bool s_started;
// 断链自愈：GATT 断链后若宿主迟迟连不上，按退避间隔主动重启 NimBLE 服务，
// 而不是只重新 advertise。只针对“曾经连上后又断开”的场景，避免设备空载时
// 每秒无意义重启。
static char s_device_name[64];
static module_data_ble_rx_cb_t s_saved_receive;
static void *s_saved_context;
static TaskHandle_t s_recovery_task;
static volatile bool s_recovery_requested;
static TickType_t s_recovery_at;
static uint32_t s_recovery_delay_ms;
static volatile uint32_t s_restart_count;

static void ble_rx_task(void *arg)
{
    (void)arg;
    ble_rx_message_t message;
    for (;;) {
        // 100ms 超时让"队列满时只置 pending 标志"的断链事件也能被及时处理。
        const BaseType_t got = xQueueReceive(s_rx_queue, &message, pdMS_TO_TICKS(100));
        if (s_disconnect_pending) {
            s_disconnect_pending = false;
            if (s_disconnect) s_disconnect(s_disconnect_context);
        }
        if (got != pdTRUE) continue;
        if (message.disconnected) {
            free(message.payload);
            continue;
        }
        if (s_receive) s_receive(message.payload, message.length, s_context);
        free(message.payload);
    }
}

// 必须在独立任务里停止/重启 GATT：既不能占着 NimBLE host context，也不能
// 在 s_rx_task 里删除自己。断链后先等 2s（给宿主正常重连的机会），失败则
// 每轮退避重启一次服务，直到重新收到连接事件。
static void ble_recovery_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!s_recovery_requested) continue;
        if (s_started && s_connection != BLE_HS_CONN_HANDLE_NONE) { s_recovery_requested = false; continue; }
        if ((int32_t)(xTaskGetTickCount() - s_recovery_at) < 0) continue;
        ++s_restart_count;
        ESP_LOGW(TAG, "BLE GATT service restart (link down, delay=%u ms)",
                 (unsigned)s_recovery_delay_ms);
        // 每次失败/未连上把下一次的等待翻倍；先保存再 stop/start，因为 start 会
        // 在“未请求一般重启”时重新装一个 30s 的空载检查定时器。
        const uint32_t next_delay = s_recovery_delay_ms >= 30000U ? 60000U : s_recovery_delay_ms * 2U;
        module_data_ble_gatt_stop();
        const esp_err_t err = module_data_ble_gatt_start(s_device_name, s_saved_receive, s_saved_context);
        s_recovery_delay_ms = next_delay;
        s_recovery_at = xTaskGetTickCount() + pdMS_TO_TICKS(s_recovery_delay_ms);
        // 重启后继续请求，直到 GAP_EVENT_CONNECT 成功清除；start 失败时
        // s_started 仍为 false，下一轮会再次尝试。
        s_recovery_requested = true;
        if (err != ESP_OK) ESP_LOGE(TAG, "BLE GATT service restart failed: %d", (int)err);
    }
}

static void advertise(void);

static void nimble_host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
    // nimble_port_freertos_deinit already deletes this host task.
}

static const ble_uuid128_t s_service_uuid = BLE_UUID128_INIT(0x01, 0x00, 0x10, 0x6a, 0x0e, 0xf7, 0xf4, 0xa9, 0xe0, 0x4d, 0x4c, 0x21, 0x01, 0x00, 0x86, 0x9b);
// 128 位 UUID 必须逐字节匹配约定的最后两段：write=...0002、notify=...0003；
// 之前误把 128 位中的第二个 9b860001 固定段写成 9b860001，导致 GATT 特征
// 变成 9b860001-...-0002/0003，与宿主 profile/开发指南不一致。BLE_UUID128_INIT
// 是小端字节序，索引 12 才是 UUID 字符串里的 9b860002/9b860003。
static const ble_uuid128_t s_write_uuid = BLE_UUID128_INIT(0x02, 0x00, 0x10, 0x6a, 0x0e, 0xf7, 0xf4, 0xa9, 0xe0, 0x4d, 0x4c, 0x21, 0x02, 0x00, 0x86, 0x9b);
static const ble_uuid128_t s_notify_uuid = BLE_UUID128_INIT(0x03, 0x00, 0x10, 0x6a, 0x0e, 0xf7, 0xf4, 0xa9, 0xe0, 0x4d, 0x4c, 0x21, 0x03, 0x00, 0x86, 0x9b);

static int access_cb(uint16_t connection, uint16_t attribute, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)connection; (void)attribute; (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    const uint8_t *payload = NULL; size_t length = 0;
    if (OS_MBUF_PKTLEN(ctxt->om) > 20) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    uint8_t fragment[20];
    uint16_t copied = 0;
    const int result = ble_hs_mbuf_to_flat(ctxt->om, fragment, sizeof(fragment), &copied);
    if (result != 0 || copied > sizeof(fragment)) return BLE_ATT_ERR_UNLIKELY;
    if (!module_data_ble_reassembler_push(&s_rx, fragment, (size_t)copied, &payload, &length)) return 0;
    /* Running module_data_service here can synchronously send a notification
     * while NimBLE is handling the GATT write. Defer it out of host context. */
    uint8_t *copy = malloc(length);
    if (!copy) return BLE_ATT_ERR_INSUFFICIENT_RES;
    memcpy(copy, payload, length);
    const ble_rx_message_t message = {.payload = copy, .length = length};
    if (!s_rx_queue || xQueueSend(s_rx_queue, &message, 0) != pdTRUE) {
        free(copy);
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
}

static const struct ble_gatt_svc_def s_services[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &s_service_uuid.u,
      .characteristics = (struct ble_gatt_chr_def[]) {
          /* 写特征要求加密链路：会话 token 必须只在 BLE 链路层加密后
           * 传输（F-REVIEW-2 §D2）。SMP 采用 Just Works（无 MITM 保护），
           * 应用层挑战-响应另外证明模块持有 32 字节会话密钥。 */
          { .uuid = &s_write_uuid.u, .access_cb = access_cb,
            .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC },
          { .uuid = &s_notify_uuid.u, .access_cb = access_cb,
            .val_handle = &s_notify_handle, .flags = BLE_GATT_CHR_F_NOTIFY },
          { 0 }
      } },
    { 0 }
};

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    if (event->type == BLE_GAP_EVENT_CONNECT) {
        s_connection = event->connect.status == 0 ? event->connect.conn_handle : BLE_HS_CONN_HANDLE_NONE;
        if (event->connect.status == 0) { s_recovery_requested = false; s_recovery_delay_ms = 2000U; }
        module_data_ble_reassembler_reset(&s_rx);
    } else if (event->type == BLE_GAP_EVENT_DISCONNECT) {
        ESP_LOGW(TAG, "BLE disconnect reason=%d", event->disconnect.reason);
        s_connection = BLE_HS_CONN_HANDLE_NONE; module_data_ble_reassembler_reset(&s_rx);
        s_recovery_delay_ms = 2000U;
        s_recovery_at = xTaskGetTickCount() + pdMS_TO_TICKS(s_recovery_delay_ms);
        s_recovery_requested = true;
        // 不能在这里直接取数据服务的锁：NimBLE host 任务若被应用锁阻塞，
        // 数据服务的 notify 完成等待就可能反过来等这个任务。置标志并唤醒
        // 接收任务，由它回调数据服务清理 BLE lane 的会话。
        s_disconnect_pending = true;
        if (s_rx_queue) {
            const ble_rx_message_t wake = {.disconnected = true};
            (void)xQueueSend(s_rx_queue, &wake, 0);
        }
        if (s_started) advertise();
    } else if (event->type == BLE_GAP_EVENT_NOTIFY_TX &&
               event->notify_tx.conn_handle == s_connection && event->notify_tx.attr_handle == s_notify_handle) {
        s_notify_status = event->notify_tx.status;
        if (s_notify_done) xSemaphoreGive(s_notify_done);
    }
    return 0;
}

static void advertise(void)
{
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (uint8_t *)ble_svc_gap_device_name(); fields.name_len = strlen(ble_svc_gap_device_name()); fields.name_is_complete = 1;
    ble_gap_adv_set_fields(&fields);
    struct ble_gap_adv_params params = {0}; params.conn_mode = BLE_GAP_CONN_MODE_UND; params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
}

static void on_sync(void)
{
    const int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed rc=%d", rc);
        return;
    }
    advertise();
}

esp_err_t module_data_ble_gatt_start(const char *device_name, module_data_ble_rx_cb_t receive, void *context)
{
    if (!device_name || !device_name[0] || !receive || s_started) return ESP_ERR_INVALID_ARG;
    if (strlen(device_name) >= sizeof(s_device_name)) return ESP_ERR_INVALID_ARG;
    strcpy(s_device_name, device_name);
    s_saved_receive = receive; s_saved_context = context;
    s_tx_lock = xSemaphoreCreateMutex(); if (!s_tx_lock) return ESP_ERR_NO_MEM;
    s_receive = receive; s_context = context; module_data_ble_reassembler_reset(&s_rx);
    s_rx_queue = xQueueCreate(4, sizeof(ble_rx_message_t));
    s_notify_done = xSemaphoreCreateBinary();
    if (!s_rx_queue || !s_notify_done ||
        xTaskCreate(ble_rx_task, "ble_rx_service", 8192, NULL, 5, &s_rx_task) != pdPASS) {
        if (s_rx_queue) { vQueueDelete(s_rx_queue); s_rx_queue = NULL; }
        if (s_notify_done) { vSemaphoreDelete(s_notify_done); s_notify_done = NULL; }
        s_receive = NULL; s_context = NULL; vSemaphoreDelete(s_tx_lock); s_tx_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t init_result = nimble_port_init();
    if (init_result != ESP_OK) {
        vTaskDelete(s_rx_task); s_rx_task = NULL;
        vQueueDelete(s_rx_queue); s_rx_queue = NULL;
        vSemaphoreDelete(s_notify_done); s_notify_done = NULL;
        vSemaphoreDelete(s_tx_lock); s_tx_lock = NULL;
        s_receive = NULL; s_context = NULL;
        return init_result;
    }
    ble_svc_gap_init(); ble_svc_gatt_init();
    ble_svc_gap_device_name_set(device_name); ble_hs_cfg.sync_cb = on_sync;
    /* 链路层配对：Just Works + LE Secure Connections + 绑定持久化。
     * 主机侧 BlueZ 在业务连接前调用 Device1.Pair 完成配对；模块这里
     * 声明 NoInputNoOutput，允许 Just Works。 */
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    int rc = ble_gatts_count_cfg(s_services); if (rc) goto fail;
    rc = ble_gatts_add_svcs(s_services); if (rc) goto fail;
    if (!s_recovery_task &&
        xTaskCreate(ble_recovery_task, "ble_recovery", 8192, NULL, 4, &s_recovery_task) != pdPASS) {
        ESP_LOGE(TAG, "BLE recovery task create failed");
        goto fail;
    }
    s_started = true; nimble_port_freertos_init(nimble_host_task); ESP_LOGI(TAG, "BLE GATT service ready");
    // 即使从未连接过（主机侧 BlueZ 一直卡在连接/服务发现失败），也每隔一段
    // 时间主动重启一次 GATT 服务，避免一次初始化异常导致永久“正在连接”。
    // 连上后 GAP_EVENT_CONNECT 会清掉请求，不再重启。
    if (!s_recovery_requested) {
        s_recovery_delay_ms = 30000U;
        s_recovery_at = xTaskGetTickCount() + pdMS_TO_TICKS(s_recovery_delay_ms);
        s_recovery_requested = true;
    }
    return ESP_OK;
fail:
    s_receive = NULL; s_context = NULL;
    if (s_rx_task) { vTaskDelete(s_rx_task); s_rx_task = NULL; }
    if (s_rx_queue) { vQueueDelete(s_rx_queue); s_rx_queue = NULL; }
    if (s_notify_done) { vSemaphoreDelete(s_notify_done); s_notify_done = NULL; }
    vSemaphoreDelete(s_tx_lock); s_tx_lock = NULL;
    nimble_port_deinit(); return ESP_FAIL;
}

void module_data_ble_gatt_stop(void)
{
    s_recovery_requested = false;
    if (!s_started) return;
    if (s_connection != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_connection, BLE_ERR_REM_USER_CONN_TERM);
    s_connection = BLE_HS_CONN_HANDLE_NONE; s_receive = NULL; s_context = NULL; s_started = false;
    nimble_port_stop(); nimble_port_freertos_deinit(); nimble_port_deinit();
    if (s_rx_task) { vTaskDelete(s_rx_task); s_rx_task = NULL; }
    if (s_rx_queue) {
        ble_rx_message_t message;
        while (xQueueReceive(s_rx_queue, &message, 0) == pdTRUE) free(message.payload);
        vQueueDelete(s_rx_queue); s_rx_queue = NULL;
    }
    if (s_notify_done) { vSemaphoreDelete(s_notify_done); s_notify_done = NULL; }
    if (s_tx_lock) { vSemaphoreDelete(s_tx_lock); s_tx_lock = NULL; }
}

static bool emit_fragment(const uint8_t *fragment, size_t length, void *context)
{
    (void)context;
    if (s_connection == BLE_HS_CONN_HANDLE_NONE) { ESP_LOGW(TAG, "notify without BLE connection"); return false; }
    if (!s_notify_done) { ESP_LOGE(TAG, "notify completion semaphore missing"); return false; }
    int rc = BLE_HS_ENOMEM;
    for (unsigned attempt = 0; attempt < 24; ++attempt) {
        while (xSemaphoreTake(s_notify_done, 0) == pdTRUE) { }
        s_notify_status = BLE_HS_EBUSY;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(fragment, length);
        if (!om) {
            if (attempt == 23) { ESP_LOGW(TAG, "notify mbuf allocation exhausted retries"); return false; }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        rc = ble_gatts_notify_custom(s_connection, s_notify_handle, om);
        if (rc == 0) break;
        if (rc != BLE_HS_ENOMEM) { ESP_LOGW(TAG, "notify enqueue failed rc=%d", rc); return false; }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (rc != 0) { ESP_LOGW(TAG, "notify enqueue exhausted retries rc=%d", rc); return false; }
    /* Notifications are unacknowledged at ATT level. Wait for the NimBLE TX
     * completion event before enqueuing the next fragment to avoid overflowing
     * the controller queue on large signed package chunks. */
    if (xSemaphoreTake(s_notify_done, pdMS_TO_TICKS(3000)) != pdTRUE) {
        ESP_LOGW(TAG, "notify TX completion timeout");
        return false;
    }
    if (s_notify_status != 0) ESP_LOGW(TAG, "notify TX failed status=%d", s_notify_status);
    return s_notify_status == 0 && s_connection != BLE_HS_CONN_HANDLE_NONE;
}

bool module_data_ble_gatt_send(const uint8_t *payload, size_t length)
{
    if (!s_tx_lock || !s_started) return false;
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    const bool ok = module_data_ble_encode(s_message_id++, payload, length, emit_fragment, NULL);
    xSemaphoreGive(s_tx_lock); return ok;
}

bool module_data_ble_gatt_send_callback(const uint8_t *payload, size_t length, void *context)
{
    (void)context; return module_data_ble_gatt_send(payload, length);
}

void module_data_ble_gatt_set_disconnect_callback(module_data_ble_disconnect_cb_t callback,
                                                  void *context)
{
    s_disconnect = callback;
    s_disconnect_context = context;
}

uint32_t module_data_ble_gatt_restart_count(void)
{
    return s_restart_count;
}
