#include "module_transport_identity.h"

#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/ecp.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "MODULE_TRANSPORT_ID";

static int identity_random(void *context, unsigned char *out, size_t length)
{
    (void)context;
    esp_fill_random(out, length);
    return 0;
}

static bool nvs_load_string(nvs_handle_t handle, const char *name, char *out, size_t size)
{
    size_t length = size;
    return nvs_get_str(handle, name, out, &length) == ESP_OK && length > 1;
}

static void hex_lower(const uint8_t *input, size_t length, char *out)
{
    for (size_t i = 0; i < length; ++i) sprintf(out + 2 * i, "%02x", input[i]);
    out[2 * length] = '\0';
}

static void generate_identity(nvs_handle_t handle, uint8_t module_id,
                              module_transport_identity_t *identity,
                              const module_transport_identity_config_t *config)
{
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    mbedtls_x509write_cert cert;
    mbedtls_x509write_crt_init(&cert);
    ESP_ERROR_CHECK(mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)));
    ESP_ERROR_CHECK(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key),
                                        identity_random, NULL));
    ESP_ERROR_CHECK(mbedtls_pk_write_key_pem(&key, (unsigned char *)identity->key_pem,
                                              sizeof(identity->key_pem)));
    mbedtls_x509write_crt_set_version(&cert, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&cert, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&cert, &key);
    mbedtls_x509write_crt_set_issuer_key(&cert, &key);
    unsigned char serial[16];
    esp_fill_random(serial, sizeof(serial));
    serial[0] = (unsigned char)((serial[0] & 0x7f) | 1);
    ESP_ERROR_CHECK(mbedtls_x509write_crt_set_serial_raw(&cert, serial, sizeof(serial)));
    char name[32];
    snprintf(name, sizeof(name), "CN=%u", (unsigned)module_id);
    ESP_ERROR_CHECK(mbedtls_x509write_crt_set_subject_name(&cert, name));
    ESP_ERROR_CHECK(mbedtls_x509write_crt_set_issuer_name(&cert, name));
    ESP_ERROR_CHECK(mbedtls_x509write_crt_set_validity(&cert, "20260101000000",
                                                        "20560101000000"));
    ESP_ERROR_CHECK(mbedtls_x509write_crt_set_basic_constraints(&cert, 0, -1));
    ESP_ERROR_CHECK(mbedtls_x509write_crt_set_key_usage(
        &cert, MBEDTLS_X509_KU_DIGITAL_SIGNATURE));
    ESP_ERROR_CHECK(mbedtls_x509write_crt_pem(&cert, (unsigned char *)identity->cert_pem,
                                               sizeof(identity->cert_pem), identity_random, NULL));
    ESP_ERROR_CHECK(nvs_set_str(handle, config->cert_key, identity->cert_pem));
    ESP_ERROR_CHECK(nvs_set_str(handle, config->key_key, identity->key_pem));
    mbedtls_x509write_crt_free(&cert);
    mbedtls_pk_free(&key);
    ESP_LOGI(TAG, "generated per-device TLS identity CN=%u", (unsigned)module_id);
}

esp_err_t module_transport_identity_load_or_create(
    const module_transport_identity_config_t *config,
    module_transport_identity_t *identity)
{
    if (!config || !identity || !config->nvs_namespace || !config->nvs_namespace[0] ||
        !config->cert_key || !config->cert_key[0] ||
        !config->key_key || !config->key_key[0]) return ESP_ERR_INVALID_ARG;
    memset(identity, 0, sizeof(*identity));
    nvs_handle_t handle;
    esp_err_t err = nvs_open(config->nvs_namespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    if (!nvs_load_string(handle, config->cert_key, identity->cert_pem, sizeof(identity->cert_pem)) ||
        !nvs_load_string(handle, config->key_key, identity->key_pem, sizeof(identity->key_pem))) {
        generate_identity(handle, config->module_id, identity, config);
        err = nvs_commit(handle);
        if (err != ESP_OK) {
            nvs_close(handle);
            return err;
        }
    }
    nvs_close(handle);

    mbedtls_x509_crt parsed;
    mbedtls_x509_crt_init(&parsed);
    ESP_ERROR_CHECK(mbedtls_x509_crt_parse(&parsed, (unsigned char *)identity->cert_pem,
                                            strlen(identity->cert_pem) + 1));
    uint8_t digest[32];
    ESP_ERROR_CHECK(mbedtls_sha256(parsed.raw.p, parsed.raw.len, digest, 0));
    hex_lower(digest, sizeof(digest), identity->pin_sha256);
    mbedtls_x509_crt_free(&parsed);
    ESP_LOGI(TAG, "data-plane identity ready pin=%s", identity->pin_sha256);
    return ESP_OK;
}
