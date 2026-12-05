#include "data_lan.h"

#include "module_data_tls.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "XT_DATA_LAN";

#define DATA_LAN_MAX_FRAME 65536
#define DATA_LAN_TASK_STACK 12288

static data_lan_config_t s_cfg;
static char s_instance[65];
static char s_token[97];
static data_lan_command_cb_t s_command;
static void *s_command_context;

static module_data_tls_t *s_tls;
static int s_client = -1;
static int s_server = -1;
static volatile bool s_ready;
static volatile bool s_stop;
static uint32_t s_tx = 1;
static SemaphoreHandle_t s_lock;

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t length)
{
    crc = ~crc;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

static bool tls_write_all(const uint8_t *data, size_t length)
{
    while (length) {
        const int n = module_data_tls_write(s_tls, data, length);
        if (n <= 0) return false;
        data += n;
        length -= (size_t)n;
    }
    return true;
}

static bool tls_read_all(uint8_t *data, size_t length)
{
    while (length) {
        const int n = module_data_tls_read(s_tls, data, length);
        if (n <= 0) return false;
        data += n;
        length -= (size_t)n;
    }
    return true;
}

// 调用方必须持有 s_lock。帧格式与 module_data_service 完全一致：
// 4 字节大端长度（JSON+CRC） + JSON + 小端 CRC32。
static bool send_json_locked(const char *event, cJSON *body)
{
    if (!s_tls || !s_ready || !event) return false;
    cJSON_AddStringToObject(body, "event", event);
    cJSON_AddNumberToObject(body, "version", 1);
    cJSON_AddNumberToObject(body, "module_id", s_cfg.module_id);
    cJSON_AddStringToObject(body, "module_instance", s_instance);
    cJSON_AddNumberToObject(body, "seq", (double)s_tx++);

    char *json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!json) return false;
    const size_t length = strlen(json);
    if (length + 8 > DATA_LAN_MAX_FRAME) { free(json); return false; }

    const uint32_t total = (uint32_t)(length + 4);
    uint8_t *frame = malloc(length + 8);
    if (!frame) { free(json); return false; }
    frame[0] = (uint8_t)(total >> 24);
    frame[1] = (uint8_t)(total >> 16);
    frame[2] = (uint8_t)(total >> 8);
    frame[3] = (uint8_t)total;
    memcpy(frame + 4, json, length);
    const uint32_t crc = crc32_update(0, (const uint8_t *)json, length);
    frame[4 + length + 0] = (uint8_t)crc;
    frame[4 + length + 1] = (uint8_t)(crc >> 8);
    frame[4 + length + 2] = (uint8_t)(crc >> 16);
    frame[4 + length + 3] = (uint8_t)(crc >> 24);
    const bool ok = tls_write_all(frame, length + 8);
    free(frame);
    free(json);
    return ok;
}

static void handle_json(const char *text)
{
    cJSON *object = cJSON_Parse(text);
    if (!object) { ESP_LOGW(TAG, "reject malformed json"); return; }
    const cJSON *event = cJSON_GetObjectItemCaseSensitive(object, "event");
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(object, "version");
    const cJSON *module = cJSON_GetObjectItemCaseSensitive(object, "module_id");
    const cJSON *instance = cJSON_GetObjectItemCaseSensitive(object, "module_instance");
    const char *name = cJSON_IsString(event) ? event->valuestring : "";

    const bool is_open = strcmp(name, "session_open") == 0;
    if (!cJSON_IsString(event) || !cJSON_IsNumber(version) || version->valuedouble != 1 ||
        !cJSON_IsNumber(module) || module->valuedouble != s_cfg.module_id ||
        !cJSON_IsString(instance) || strcmp(instance->valuestring, s_instance) != 0) {
        ESP_LOGW(TAG, "reject %s: identity/version mismatch", name);
        cJSON_Delete(object);
        return;
    }

    if (is_open) {
        const cJSON *token = cJSON_GetObjectItemCaseSensitive(object, "token");
        const cJSON *choice = cJSON_GetObjectItemCaseSensitive(object, "transport_choice");
        if (!cJSON_IsString(token) || strcmp(token->valuestring, s_token) != 0) {
            ESP_LOGW(TAG, "session_open rejected: token mismatch");
            cJSON_Delete(object);
            return;
        }
        if (choice && (!cJSON_IsString(choice) || strcmp(choice->valuestring, "hotspot_lan") != 0)) {
            cJSON_Delete(object);
            return;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ready = true;
        s_tx = 1;
        cJSON *reply = cJSON_CreateObject();
        cJSON_AddStringToObject(reply, "token", s_token);
        cJSON_AddStringToObject(reply, "selected_transport", "hotspot_lan");
        const bool sent = send_json_locked("session_ready", reply);
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "session_ready sent=%d", sent);
        cJSON_Delete(object);
        return;
    }

    if (!s_ready) { cJSON_Delete(object); return; }

    if (strcmp(name, "ping") == 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        send_json_locked("pong", cJSON_CreateObject());
        xSemaphoreGive(s_lock);
    } else if (strcmp(name, "session_close") == 0 || strcmp(name, "stop") == 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        send_json_locked("session_close", cJSON_CreateObject());
        s_ready = false;
        xSemaphoreGive(s_lock);
    } else if (strcmp(name, "data") == 0) {
        const cJSON *payload = cJSON_GetObjectItemCaseSensitive(object, "payload");
        if (!cJSON_IsString(payload)) { cJSON_Delete(object); return; }
        const size_t encoded_length = strlen(payload->valuestring);
        uint8_t *decoded = calloc(1, encoded_length + 1);
        size_t decoded_length = 0;
        if (!decoded ||
            mbedtls_base64_decode(decoded, encoded_length, &decoded_length,
                                  (const unsigned char *)payload->valuestring, encoded_length) != 0) {
            free(decoded);
            cJSON_Delete(object);
            return;
        }
        cJSON *command = cJSON_ParseWithLength((const char *)decoded, decoded_length);
        free(decoded);
        cJSON *result = NULL;
        if (cJSON_IsObject(command) && s_command) result = s_command(command, s_command_context);
        cJSON_Delete(command);
        if (!result) result = cJSON_CreateObject();
        char *result_text = cJSON_PrintUnformatted(result);
        cJSON_Delete(result);
        if (result_text) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            cJSON *reply = cJSON_CreateObject();
            cJSON_AddStringToObject(reply, "payload", result_text);
            send_json_locked("data", reply);
            xSemaphoreGive(s_lock);
            free(result_text);
        }
    } else if (s_command) {
        // 未知 event 交给命令回调，回调返回非空就作为 data 回包。
        cJSON *result = s_command(object, s_command_context);
        if (result) {
            char *text = cJSON_PrintUnformatted(result);
            cJSON_Delete(result);
            if (text) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                cJSON *reply = cJSON_CreateObject();
                cJSON_AddStringToObject(reply, "payload", text);
                send_json_locked("data", reply);
                xSemaphoreGive(s_lock);
                free(text);
            }
        }
    }
    cJSON_Delete(object);
}

static void serve_client(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ready = false;
    s_tx = 1;
    xSemaphoreGive(s_lock);

    uint8_t header[4];
    while (!s_stop) {
        if (!tls_read_all(header, sizeof(header))) break;
        const uint32_t length = ((uint32_t)header[0] << 24) | ((uint32_t)header[1] << 16) |
                                ((uint32_t)header[2] << 8) | header[3];
        if (length < 4 || length > DATA_LAN_MAX_FRAME) break;
        uint8_t *payload = calloc(1, length);
        if (!payload) break;
        if (!tls_read_all(payload, length)) { free(payload); break; }
        const uint32_t expected = (uint32_t)payload[length - 4] |
                                  ((uint32_t)payload[length - 3] << 8) |
                                  ((uint32_t)payload[length - 2] << 16) |
                                  ((uint32_t)payload[length - 1] << 24);
        if (crc32_update(0, payload, length - 4) != expected) {
            ESP_LOGW(TAG, "frame crc mismatch");
            free(payload);
            break;
        }
        char *text = calloc(1, length - 3);
        if (text) {
            memcpy(text, payload, length - 4);
            handle_json(text);
            free(text);
        }
        free(payload);
    }
}

static void data_lan_task(void *argument)
{
    (void)argument;
    const int yes = 1;
    s_server = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (s_server < 0) {
        ESP_LOGE(TAG, "socket failed");
        vTaskDelete(NULL);
        return;
    }
    setsockopt(s_server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(s_cfg.port);
    if (bind(s_server, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(s_server, 1) != 0) {
        ESP_LOGE(TAG, "bind/listen %u failed", (unsigned)s_cfg.port);
        close(s_server);
        s_server = -1;
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "listening on %u (TLS)", (unsigned)s_cfg.port);

    while (!s_stop) {
        struct sockaddr_in peer;
        socklen_t peer_length = sizeof(peer);
        const int client = accept(s_server, (struct sockaddr *)&peer, &peer_length);
        if (client < 0) continue;
        struct timeval timeout = {.tv_sec = 3, .tv_usec = 0};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        module_data_tls_t *tls = module_data_tls_accept(client);
        if (!tls) {
            ESP_LOGW(TAG, "TLS handshake failed");
            shutdown(client, SHUT_RDWR);
            close(client);
            continue;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_tls = tls;
        s_client = client;
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "client connected");

        serve_client();

        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_ready = false;
        if (s_tls) { module_data_tls_close(s_tls); s_tls = NULL; }
        s_client = -1;
        xSemaphoreGive(s_lock);
        shutdown(client, SHUT_RDWR);
        close(client);
        ESP_LOGI(TAG, "client disconnected");
    }
    close(s_server);
    s_server = -1;
    vTaskDelete(NULL);
}

void data_lan_set_command(data_lan_command_cb_t callback, void *context)
{
    s_command = callback;
    s_command_context = context;
}

bool data_lan_start(const data_lan_config_t *config)
{
    if (!config || !config->module_instance || !config->token || !config->cert_pem ||
        !config->key_pem || !config->pin_sha256 || config->module_id == 0 || config->port == 0)
        return false;
    s_cfg = *config;
    s_cfg.module_instance = s_instance;
    strlcpy(s_instance, config->module_instance, sizeof(s_instance));
    strlcpy(s_token, config->token, sizeof(s_token));
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return false;

    module_data_tls_set_identity(config->cert_pem, config->key_pem, config->pin_sha256);
    if (xTaskCreate(data_lan_task, "xt_data_lan", DATA_LAN_TASK_STACK, NULL, 5, NULL) != pdPASS)
        return false;
    return true;
}

bool data_lan_ready(void) { return s_ready; }

bool data_lan_publish(const char *json)
{
    if (!json || !s_ready || !s_lock) return false;
    const size_t length = strlen(json);
    size_t encoded_length = 0;
    uint8_t *encoded = calloc(1, length * 2 + 4);
    if (!encoded) return false;
    if (mbedtls_base64_encode(encoded, length * 2 + 4, &encoded_length,
                              (const unsigned char *)json, length) != 0) {
        free(encoded);
        return false;
    }
    encoded[encoded_length] = '\0';
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "payload", (const char *)encoded);
    const bool ok = send_json_locked("data", body);
    xSemaphoreGive(s_lock);
    free(encoded);
    return ok;
}
