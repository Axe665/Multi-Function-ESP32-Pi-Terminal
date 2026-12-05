#include "module_device_https.h"

#include <string.h>
#include <stdio.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/x509_csr.h"
#include "nvs.h"

#define MDEV_NAMESPACE "mdevhttps"
#define MDEV_CERT_MAX  2048
#define MDEV_KEY_MAX   1024
#define MDEV_HEX_LEN   65

static const char *TAG = "mdev_https";

static httpd_handle_t s_server;
static module_device_https_config_t s_config;
static bool s_running;
static char s_cert[MDEV_CERT_MAX];
static char s_key[MDEV_KEY_MAX];
static char s_token[MDEV_HEX_LEN];
static char s_pin[MDEV_HEX_LEN];
static char s_identity[65];
static module_device_https_wifi_fn s_wifi_fn;
static void *s_wifi_context;

static int rng_cb(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    esp_fill_random(out, (uint32_t)len);
    return 0;
}

static void to_hex(const unsigned char *in, size_t len, char *out)
{
    for (size_t i = 0; i < len; ++i) sprintf(out + 2 * i, "%02x", in[i]);
    out[2 * len] = 0;
}

static bool nvs_load(nvs_handle_t handle, const char *key, char *out, size_t capacity)
{
    size_t size = capacity;
    return nvs_get_str(handle, key, out, &size) == ESP_OK && size > 1;
}

// 生成并持久化身份：32 字节 token + ECDSA P-256 自签证书（CN=module_instance）。
static esp_err_t ensure_identity(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(MDEV_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;

    if (!nvs_load(handle, "token", s_token, sizeof(s_token))) {
        unsigned char bytes[32];
        esp_fill_random(bytes, sizeof(bytes));
        to_hex(bytes, sizeof(bytes), s_token);
        ESP_ERROR_CHECK(nvs_set_str(handle, "token", s_token));
    }

    if (!nvs_load(handle, "cert", s_cert, sizeof(s_cert))
        || !nvs_load(handle, "key", s_key, sizeof(s_key))) {
        mbedtls_pk_context key;
        mbedtls_x509write_cert cert;
        mbedtls_pk_init(&key);
        mbedtls_x509write_crt_init(&cert);

        ESP_ERROR_CHECK(mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)));
        ESP_ERROR_CHECK(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key),
                                           rng_cb, NULL));
        ESP_ERROR_CHECK(mbedtls_pk_write_key_pem(&key, (unsigned char *)s_key, sizeof(s_key)));

        unsigned char serial[16];
        esp_fill_random(serial, sizeof(serial));
        serial[0] = (unsigned char)((serial[0] & 0x7f) | 1);

        // 这几个 setter 在 mbedTLS 里返回 void（不是 int），不能包 ESP_ERROR_CHECK。
        mbedtls_x509write_crt_set_version(&cert, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&cert, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&cert, &key);
        mbedtls_x509write_crt_set_issuer_key(&cert, &key);
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_serial_raw(&cert, serial, sizeof(serial)));
        char name[96];
        snprintf(name, sizeof(name), "CN=%.64s", s_identity);
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_subject_name(&cert, name));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_issuer_name(&cert, name));
        // 有效期给足：设备不联网校时，窗口越宽越不容易因时钟漂移失效。
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_validity(&cert, "20260101000000",
                                                          "20560101000000"));
        mbedtls_x509write_crt_set_basic_constraints(&cert, 0, -1);
        mbedtls_x509write_crt_set_key_usage(&cert, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
        ESP_ERROR_CHECK(mbedtls_x509write_crt_pem(&cert, (unsigned char *)s_cert, sizeof(s_cert),
                                                 rng_cb, NULL));
        ESP_ERROR_CHECK(nvs_set_str(handle, "cert", s_cert));
        ESP_ERROR_CHECK(nvs_set_str(handle, "key", s_key));
        mbedtls_x509write_crt_free(&cert);
        mbedtls_pk_free(&key);
    }
    ESP_ERROR_CHECK(nvs_commit(handle));
    nvs_close(handle);

    // 指纹 = SHA-256(证书 DER)，Pi 侧配对的 pin_sha256 就是它。
    mbedtls_x509_crt parsed;
    mbedtls_x509_crt_init(&parsed);
    esp_err_t parse = mbedtls_x509_crt_parse(&parsed, (unsigned char *)s_cert, strlen(s_cert) + 1);
    if (parse != 0) {
        mbedtls_x509_crt_free(&parsed);
        ESP_LOGE(TAG, "certificate parse failed: -0x%04x", -parse);
        return ESP_FAIL;
    }
    unsigned char digest[32];
    esp_err_t hash = mbedtls_sha256(parsed.raw.p, parsed.raw.len, digest, 0);
    mbedtls_x509_crt_free(&parsed);
    if (hash != 0) return ESP_FAIL;
    to_hex(digest, sizeof(digest), s_pin);
    return ESP_OK;
}

static bool bearer_ok(httpd_req_t *req)
{
    char header[96];
    if (httpd_req_get_hdr_value_str(req, "Authorization", header, sizeof(header)) != ESP_OK)
        return false;
    const char *prefix = "Bearer ";
    if (strncmp(header, prefix, strlen(prefix)) != 0) return false;
    return strcmp(header + strlen(prefix), s_token) == 0;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *object, int status)
{
    char *text = cJSON_PrintUnformatted(object);
    cJSON_Delete(object);
    if (!text) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "encode");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, status == 200 ? "200 OK" : "400 Bad Request");
    esp_err_t err = httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
    cJSON_free(text);
    return err;
}

static cJSON *fail_json(const char *why)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", false);
    cJSON_AddStringToObject(j, "error", why);
    return j;
}

// status：组件补公共字段，业务状态由应用回调提供。
static cJSON *build_status(void)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    cJSON_AddStringToObject(j, "schema", "module.device.v1");
    cJSON_AddStringToObject(j, "device_id", s_identity);
    cJSON_AddNumberToObject(j, "module_id", s_config.module_id);
    cJSON_AddStringToObject(j, "app", s_config.app_name ? s_config.app_name : "module");
    cJSON_AddStringToObject(j, "version", s_config.version ? s_config.version : "0");
    cJSON_AddNumberToObject(j, "uptime_ms", (double)(esp_timer_get_time() / 1000));
    if (s_config.status_json) {
        cJSON *extra = (cJSON *)s_config.status_json(s_config.context);
        if (extra) {
            cJSON *child = extra->child;
            while (child) {
                cJSON *copy = cJSON_Duplicate(child, true);
                if (copy) cJSON_AddItemToObject(j, copy->string, copy);
                child = child->next;
            }
            cJSON_Delete(extra);
        }
    }
    return j;
}

static esp_err_t rpc_handler(httpd_req_t *req)
{
    if (!bearer_ok(req)) return send_json(req, fail_json("unauthorized"), 400);

    if (req->content_len <= 0 || req->content_len > 4096)
        return send_json(req, fail_json("bad length"), 400);

    char *body = calloc(1, (size_t)req->content_len + 1);
    if (!body) return send_json(req, fail_json("no memory"), 400);
    int received = 0;
    while (received < req->content_len) {
        int chunk = httpd_req_recv(req, body + received, (size_t)(req->content_len - received));
        if (chunk <= 0) {
            free(body);
            return send_json(req, fail_json("recv failed"), 400);
        }
        received += chunk;
    }

    cJSON *request = cJSON_Parse(body);
    free(body);
    if (!request) return send_json(req, fail_json("bad json"), 400);
    const cJSON *op = cJSON_GetObjectItemCaseSensitive(request, "op");
    if (!cJSON_IsString(op)) {
        cJSON_Delete(request);
        return send_json(req, fail_json("missing op"), 400);
    }

    if (strcmp(op->valuestring, "status") == 0) {
        cJSON_Delete(request);
        return send_json(req, build_status(), 200);
    }
    if (strcmp(op->valuestring, "provision") == 0) {
        // Pi 首次配对：拿到 token 与证书指纹后写进配对文件。
        cJSON *reply = cJSON_CreateObject();
        cJSON_AddBoolToObject(reply, "ok", true);
        cJSON_AddStringToObject(reply, "device_id", s_identity);
        cJSON_AddStringToObject(reply, "token", s_token);
        cJSON_AddStringToObject(reply, "pin_sha256", s_pin);
        cJSON_AddNumberToObject(reply, "port", s_config.port ? s_config.port : 8443);
        cJSON_Delete(request);
        return send_json(req, reply, 200);
    }
    if (strcmp(op->valuestring, "set_wifi") == 0 && s_wifi_fn) {
        const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(request, "ssid");
        const cJSON *password = cJSON_GetObjectItemCaseSensitive(request, "password");
        esp_err_t err = ESP_ERR_INVALID_ARG;
        if (cJSON_IsString(ssid) && cJSON_IsString(password))
            err = s_wifi_fn(s_wifi_context, ssid->valuestring, password->valuestring);
        cJSON_Delete(request);
        if (err != ESP_OK) return send_json(req, fail_json("wifi rejected"), 400);
        cJSON *reply = cJSON_CreateObject();
        cJSON_AddBoolToObject(reply, "ok", true);
        return send_json(req, reply, 200);
    }

    if (s_config.command_json) {
        cJSON *reply = (cJSON *)s_config.command_json(s_config.context, op->valuestring, request);
        cJSON_Delete(request);
        if (reply) return send_json(req, (cJSON *)reply, 200);
        return send_json(req, fail_json("unknown op"), 400);
    }
    cJSON_Delete(request);
    return send_json(req, fail_json("unknown op"), 400);
}

esp_err_t module_device_https_start(const module_device_https_config_t *config)
{
    if (s_running) return ESP_OK;
    if (!config || !config->module_instance || !config->module_instance[0])
        return ESP_ERR_INVALID_ARG;

    s_config = *config;
    if (s_config.port == 0) s_config.port = 8443;
    snprintf(s_identity, sizeof(s_identity), "%.64s", config->module_instance);

    esp_err_t err = ensure_identity();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "identity unavailable");
        return err;
    }

    httpd_ssl_config_t ssl = HTTPD_SSL_CONFIG_DEFAULT();
    ssl.port_secure = s_config.port;
    ssl.servercert = (const unsigned char *)s_cert;
    ssl.servercert_len = strlen(s_cert) + 1;
    ssl.prvtkey_pem = (const unsigned char *)s_key;
    ssl.prvtkey_len = strlen(s_key) + 1;
    // TLS 版本由 esp_https_server 的 mbedTLS 配置决定（默认已是 TLS 1.2+）；
    // httpd_config_t 在 IDF 5.5 里没有 tls_version 字段，别在这里设。
    ssl.httpd.max_open_sockets = 2;
    ssl.httpd.lru_purge_enable = true;

    err = httpd_ssl_start(&s_server, &ssl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_ssl_start failed: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    static const httpd_uri_t rpc = {.uri = "/v1/rpc", .method = HTTP_POST, .handler = rpc_handler};
    httpd_register_uri_handler(s_server, &rpc);
    s_running = true;
    ESP_LOGI(TAG, "serving %s on :%u pin=%.8s…", s_identity, s_config.port, s_pin);
    return ESP_OK;
}

void module_device_https_stop(void)
{
    if (!s_running) return;
    httpd_ssl_stop(s_server);
    s_server = NULL;
    s_running = false;
}

bool module_device_https_running(void) { return s_running; }

const char *module_device_https_fingerprint(void) { return s_running ? s_pin : ""; }

const char *module_device_https_token(void) { return s_running ? s_token : ""; }

void module_device_https_set_wifi_handler(module_device_https_wifi_fn fn, void *context)
{
    s_wifi_fn = fn;
    s_wifi_context = context;
}
