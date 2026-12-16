#include "module_data_tls.h"

#include "module_tls_identity.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "lwip/sockets.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "module_tls";

struct module_data_tls {
    mbedtls_ssl_context ssl;
    int fd;
    bool ready;
};

// 可覆盖身份：默认用 module 80 的预置证书（module_tls_identity.h），
// 其它模块在 start 前调用 module_data_tls_set_identity() 换成本机的 NVS 身份。
static const char *s_cert_pem = kModuleTlsCertPem;
static const char *s_key_pem = kModuleTlsKeyPem;
static const char *s_pin = MODULE_TLS_PIN_SHA256;

static mbedtls_ssl_config s_conf;
static mbedtls_x509_crt s_cert;
static mbedtls_pk_context s_key;
static mbedtls_entropy_context s_entropy;
static mbedtls_ctr_drbg_context s_drbg;
static bool s_conf_ready;

void module_data_tls_set_identity(const char *cert_pem, const char *key_pem, const char *pin_sha256)
{
    if (cert_pem && key_pem) { s_cert_pem = cert_pem; s_key_pem = key_pem; }
    if (pin_sha256) s_pin = pin_sha256;
}

static int tls_send(void *ctx, const unsigned char *buf, size_t len)
{
    const int fd = *(const int *)ctx;
    const int n = send(fd, buf, len, 0);
    if (n < 0) return MBEDTLS_ERR_NET_SEND_FAILED;
    return n;
}

static int tls_recv(void *ctx, unsigned char *buf, size_t len)
{
    const int fd = *(const int *)ctx;
    const int n = recv(fd, buf, len, 0);
    if (n < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
    if (n == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    return n;
}

static bool tls_config_once(void)
{
    if (s_conf_ready) return true;

    mbedtls_ssl_config_init(&s_conf);
    mbedtls_x509_crt_init(&s_cert);
    mbedtls_pk_init(&s_key);
    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);

    static const char kPersonalization[] = "module-data-tls";
    int ret = mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy,
                                    (const unsigned char *)kPersonalization,
                                    sizeof(kPersonalization) - 1);
    if (ret != 0) {
        ESP_LOGE(TAG, "ctr_drbg_seed failed -0x%04x", -ret);
        return false;
    }
    // 解析长度要带结尾 NUL：mbedtls 对 PEM 按字符串处理。
    ret = mbedtls_x509_crt_parse(&s_cert, (const unsigned char *)s_cert_pem,
                                 strlen(s_cert_pem) + 1);
    if (ret != 0) {
        ESP_LOGE(TAG, "x509_crt_parse failed -0x%04x", -ret);
        return false;
    }
    ret = mbedtls_pk_parse_key(&s_key, (const unsigned char *)s_key_pem,
                               strlen(s_key_pem) + 1, NULL, 0,
                               mbedtls_ctr_drbg_random, &s_drbg);
    if (ret != 0) {
        ESP_LOGE(TAG, "pk_parse_key failed -0x%04x", -ret);
        return false;
    }
    ret = mbedtls_ssl_config_defaults(&s_conf, MBEDTLS_SSL_IS_SERVER,
                                      MBEDTLS_SSL_TRANSPORT_STREAM,
                                      MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        ESP_LOGE(TAG, "ssl_config_defaults failed -0x%04x", -ret);
        return false;
    }
    mbedtls_ssl_conf_rng(&s_conf, mbedtls_ctr_drbg_random, &s_drbg);
    // 只允许 TLS 1.2 及以上：Pi 端固定的是证书指纹，不再接受 1.0/1.1。
    mbedtls_ssl_conf_min_tls_version(&s_conf, MBEDTLS_SSL_VERSION_TLS1_2);
    ret = mbedtls_ssl_conf_own_cert(&s_conf, &s_cert, &s_key);
    if (ret != 0) {
        ESP_LOGE(TAG, "ssl_conf_own_cert failed -0x%04x", -ret);
        return false;
    }
    s_conf_ready = true;
    ESP_LOGI(TAG, "TLS identity ready pin=%s", s_pin);
    return true;
}

module_data_tls_t *module_data_tls_accept(int fd)
{
    if (fd < 0 || !tls_config_once()) return NULL;

    module_data_tls_t *tls = calloc(1, sizeof(*tls));
    if (!tls) return NULL;
    tls->fd = fd;
    mbedtls_ssl_init(&tls->ssl);

    int ret = mbedtls_ssl_setup(&tls->ssl, &s_conf);
    if (ret != 0) {
        ESP_LOGW(TAG, "ssl_setup failed -0x%04x free=%u largest=%u", -ret,
                 (unsigned)esp_get_free_heap_size(),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        mbedtls_ssl_free(&tls->ssl);
        free(tls);
        return NULL;
    }
    mbedtls_ssl_set_bio(&tls->ssl, &tls->fd, tls_send, tls_recv, NULL);

    while ((ret = mbedtls_ssl_handshake(&tls->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            // 未协商成功一律断开：裸 TCP 回退会让整个指纹固定机制失效。
            ESP_LOGW(TAG, "handshake failed -0x%04x", -ret);
            mbedtls_ssl_free(&tls->ssl);
            free(tls);
            return NULL;
        }
    }
    tls->ready = true;
    ESP_LOGI(TAG, "TLS session established cipher=%s",
             mbedtls_ssl_get_ciphersuite(&tls->ssl));
    return tls;
}

int module_data_tls_read(module_data_tls_t *tls, uint8_t *buffer, size_t length)
{
    if (!tls || !tls->ready || !buffer || !length) return -1;
    int ret;
    do {
        ret = mbedtls_ssl_read(&tls->ssl, buffer, length);
    } while (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE);
    return ret;
}

int module_data_tls_write(module_data_tls_t *tls, const uint8_t *buffer, size_t length)
{
    if (!tls || !tls->ready || !buffer) return -1;
    size_t written = 0;
    while (written < length) {
        int ret;
        do {
            ret = mbedtls_ssl_write(&tls->ssl, buffer + written, length - written);
        } while (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE);
        if (ret <= 0) return -1;
        written += (size_t)ret;
    }
    return (int)written;
}

void module_data_tls_close(module_data_tls_t *tls)
{
    if (!tls) return;
    if (tls->ready) mbedtls_ssl_close_notify(&tls->ssl);
    mbedtls_ssl_free(&tls->ssl);
    free(tls);
}
