#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

#define PBRIDGE_MAX_PAYLOAD 2048U
#define PBRIDGE_UART 0
#define pdMS_TO_TICKS(ms) (ms)
#define pdTRUE 1
#define TAG "test"
#define ESP_LOGI(tag, fmt, ...) ((void)0)

#if defined(_WIN32)
typedef CRITICAL_SECTION native_mutex_t;
static void mutex_init(native_mutex_t *m) { InitializeCriticalSection(m); }
static void mutex_destroy(native_mutex_t *m) { DeleteCriticalSection(m); }
static void mutex_lock(native_mutex_t *m) { EnterCriticalSection(m); }
static void mutex_unlock(native_mutex_t *m) { LeaveCriticalSection(m); }
static void thread_yield(void) { Sleep(0); }
#else
typedef pthread_mutex_t native_mutex_t;
static void mutex_init(native_mutex_t *m) { assert(pthread_mutex_init(m, NULL) == 0); }
static void mutex_destroy(native_mutex_t *m) { assert(pthread_mutex_destroy(m) == 0); }
static void mutex_lock(native_mutex_t *m) { assert(pthread_mutex_lock(m) == 0); }
static void mutex_unlock(native_mutex_t *m) { assert(pthread_mutex_unlock(m) == 0); }
static void thread_yield(void) { sched_yield(); }
#endif

typedef native_mutex_t *SemaphoreHandle_t;
static uint32_t s_pbr_sequence = 1;
static uint32_t s_event_id_seq;
static SemaphoreHandle_t s_pbr_tx_mutex;
static uint8_t capture[65536];
static size_t capture_len;
static bool reject_lock;

typedef struct {
    int slot_id;
    unsigned long gen_seq;
} bridge_slot_t;
static bridge_slot_t *g_active;

static int xSemaphoreTake(SemaphoreHandle_t mutex, unsigned timeout)
{
    (void)timeout;
    if (reject_lock) return 0;
    mutex_lock(mutex);
    return pdTRUE;
}
static void xSemaphoreGive(SemaphoreHandle_t mutex) { mutex_unlock(mutex); }
static int uart_write_bytes(int port, const void *bytes, size_t len)
{
    assert(port == 0);
    size_t chunk = len > 7 ? 7 : len;
    assert(capture_len + chunk <= sizeof(capture));
    memcpy(capture + capture_len, bytes, chunk); capture_len += chunk;
    thread_yield(); /* Force opportunities for the other producer to interleave. */
    return (int)chunk;
}
static int64_t esp_timer_get_time(void) { return 0; }

/* pbr_send_frame() 在未认证路径上只调用这几个安全层入口；测试用桩让发送器
 * 直接按明文载荷走真实的 PBR1 framing，重点验证锁、分片写与序号回绕。 */
static const char *pbr_secure_bridge_id(void) { return ""; }
static bool pbr_secure_authenticated(void) { return false; }
static uint8_t pbr_secure_key_id(void) { return 0; }
static void pbr_secure_boot_id_hex32(char out[33]) { memset(out, '0', 32); out[32] = '\0'; }
static void pbr_secure_session_id_hex(char out[33]) { memset(out, '0', 32); out[32] = '\0'; }
static size_t pbr_secure_wrap_tx(uint8_t kind, const uint8_t *plain, size_t plain_len,
                                 uint8_t *out, size_t out_capacity)
{
    (void)kind;
    if (plain_len > out_capacity) return 0;
    memcpy(out, plain, plain_len);
    return plain_len;
}

#include "sender_under_test.h"

#if defined(_WIN32)
static DWORD WINAPI produce(LPVOID arg)
{
    const char *json = arg;
    for (unsigned i = 0; i < 100; ++i) assert(pbr_send_frame(1, json));
    return 0;
}
#else
static void *produce(void *arg)
{
    const char *json = arg;
    for (unsigned i = 0; i < 100; ++i) assert(pbr_send_frame(1, json));
    return NULL;
}
#endif

int main(void)
{
    native_mutex_t mutex;
    mutex_init(&mutex); s_pbr_tx_mutex = &mutex;
    char oversized[2050]; memset(oversized, 'x', sizeof(oversized)); oversized[2049] = 0;
    assert(!pbr_send_frame(1, NULL) && !pbr_send_frame(1, oversized));
    reject_lock = true; assert(!pbr_send_frame(1, "{}")); reject_lock = false;
    assert(s_pbr_sequence == 1 && capture_len == 0);
    /* 发送器不校验事件字段；这里用索引载荷，避免测试代码依赖原始 UID 语义。 */
    const char *a = "{\"event\":\"rfid_card\",\"uid_index\":"
        "\"0000000000000000000000000000000000000000000000000000000000000000\"}";
    const char *b = "{\"event\":\"detach\",\"module_id\":80}";
#if defined(_WIN32)
    HANDLE threads[2] = {CreateThread(NULL, 0, produce, (LPVOID)a, 0, NULL),
                         CreateThread(NULL, 0, produce, (LPVOID)b, 0, NULL)};
    assert(threads[0] && threads[1]);
    assert(WaitForMultipleObjects(2, threads, TRUE, 20000) == WAIT_OBJECT_0);
    CloseHandle(threads[0]); CloseHandle(threads[1]);
#else
    pthread_t threads[2];
    assert(pthread_create(&threads[0], NULL, produce, (void *)a) == 0);
    assert(pthread_create(&threads[1], NULL, produce, (void *)b) == 0);
    assert(pthread_join(threads[0], NULL) == 0);
    assert(pthread_join(threads[1], NULL) == 0);
#endif
    FILE *file = fopen("capture.bin", "wb"); assert(file);
    assert(fwrite(capture, 1, capture_len, file) == capture_len); fclose(file);
    capture_len = 0; s_pbr_sequence = UINT32_MAX;
    assert(pbr_send_frame(1, "{}") && pbr_send_frame(1, "{}"));
    assert(capture[6] == 0xff && capture[9] == 0xff);
    assert(capture[16 + 6] == 1 && capture[16 + 7] == 0 && s_pbr_sequence == 2);
    mutex_destroy(&mutex);
    puts("PASS: real PBR1 sender bounds, lock failure, fragmented UART writes, sequence wrap skips zero");
    return 0;
}
