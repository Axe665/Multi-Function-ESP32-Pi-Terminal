#include <inttypes.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "bootloader_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/sha256.h"
#include "cJSON.h"
#include "node_state.h"
#include "pogo_service.h"
#include "module_data_service.h"
#include "module_data_tls.h"
#include "mbedtls/base64.h"

#define VERSION "2.1.2"

/* 四种传输模式（docs/design/module-ble-transport.md §1/§2）。Kconfig 选择决定
 * 启动哪些服务、上报哪些字段以及插件包走哪条通道；构建脚本按模式同时生成
 * CONFIG_BT_ENABLED，LAN-only 必须不带 NimBLE。 */
#if CONFIG_APP_PI_TRANSPORT_FIXED_HOTSPOT_LAN
#define XT_TRANSPORT_MODE "fixed_hotspot_lan"
#define XT_TRANSPORT_BLE_ONLY 0
#define XT_TRANSPORT_HAS_BLE 0
#elif CONFIG_APP_PI_TRANSPORT_FIXED_BLE
#define XT_TRANSPORT_MODE "fixed_ble"
#define XT_TRANSPORT_BLE_ONLY 1
#define XT_TRANSPORT_HAS_BLE 1
#elif CONFIG_APP_PI_TRANSPORT_DUAL_BLE_FIRST
#define XT_TRANSPORT_MODE "dual_ble_first"
#define XT_TRANSPORT_BLE_ONLY 0
#define XT_TRANSPORT_HAS_BLE 1
#elif CONFIG_APP_PI_TRANSPORT_DUAL_LAN_FIRST
#define XT_TRANSPORT_MODE "dual_lan_first"
#define XT_TRANSPORT_BLE_ONLY 0
#define XT_TRANSPORT_HAS_BLE 1
#else
#error "Select one of the four APP_PI_TRANSPORT_* modes in Kconfig"
#endif

#if CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP
#define XT_PACKAGE_TRANSPORT "hotspot_lan"
#else
#define XT_PACKAGE_TRANSPORT "data"
#endif

/* 只有 BLE-only + hotspot_lan 才启动热点插件包 HTTP；它的允许对端是当前
 * Wi-Fi 网关（Pi 热点地址）或 Kconfig 覆盖值。 */
#if XT_TRANSPORT_BLE_ONLY && CONFIG_APP_PI_PACKAGE_HOTSPOT_HTTP
#define XT_HOTSPOT_PACKAGE 1
#else
#define XT_HOTSPOT_PACKAGE 0
#endif

#if XT_TRANSPORT_HAS_BLE && !CONFIG_BT_ENABLED
#error "BLE/dual transport modes require CONFIG_BT_ENABLED=y and CONFIG_BT_NIMBLE_ENABLED=y"
#endif
#if !XT_TRANSPORT_HAS_BLE && CONFIG_BT_ENABLED
#error "LAN-only transport must be built with CONFIG_BT_ENABLED=n (firmware-build MODE=LAN or build_module_variant.sh MODE=LAN does this)"
#endif

static xt_state_t state;
static SemaphoreHandle_t lock;
static nvs_handle_t store;
static char device_id[32], boot_id[33], token[65];
static char data_pin[65];
static char data_cert_pem[2048], data_key_pem[1024], ip[20]="0.0.0.0", setup_pass[24];
/* 仅 BLE/双模构建使用：GAP 名来自 Kconfig，地址取 ESP_MAC_BT 的小写冒号形式。 */
#if XT_TRANSPORT_HAS_BLE
static char ble_address[18];
#endif
#if XT_HOTSPOT_PACKAGE
static char gateway[20]="0.0.0.0";
#endif

// 插件包内嵌（EMBED_FILES 生成的 _binary_* 符号）。宿主的 install 流程会走
// package_get/package_chunk 把这两个文件拉过去，再按 ed25519 签名校验安装。
extern const uint8_t _binary_embedded_package_json_start[];
extern const uint8_t _binary_embedded_package_json_end[];
extern const uint8_t _binary_embedded_package_tar_zst_start[];
extern const uint8_t _binary_embedded_package_tar_zst_end[];

static size_t embedded_package_read(const char *file, uint32_t offset,
                                    uint8_t *buffer, size_t capacity,
                                    uint32_t *total, void *context) {
    (void)context;
    if (!file || !buffer || !total || !capacity) return 0;
    const uint8_t *begin = NULL, *end = NULL;
    if (strcmp(file, "package.json") == 0) {
        begin = _binary_embedded_package_json_start;
        end = _binary_embedded_package_json_end;
    } else if (strcmp(file, "package.tar.zst") == 0) {
        begin = _binary_embedded_package_tar_zst_start;
        end = _binary_embedded_package_tar_zst_end;
    } else {
        return 0;
    }
    const size_t length = (size_t)(end - begin);
    if (!length || length > UINT32_MAX) return 0;
    *total = (uint32_t)length;
    if (offset >= length) return 0;
    size_t count = length - offset;
    if (count > capacity) count = capacity;
    memcpy(buffer, begin + offset, count);
    return count;
}
static bool wifi_up, setup_ap;
/* 事件循环里只置位，由主循环负责打印：事件处理器跑在 esp_event 任务里，
 * 直接在它里面 printf 会去抢 stdio 锁（内部 portENTER_CRITICAL），与事件
 * 循环自身的临界区重入，IDF 5.5 上表现为
 *   assert failed: spinlock_acquire spinlock.h:142 (lock->count == 0)
 * 然后重启 —— 结果是 WiFi 一拿到 IP 就复位，wifi_up 永远读不到 true。 */
static volatile bool wifi_ready_pending;

static int rng(void *ctx, unsigned char *out, size_t n) { (void)ctx; esp_fill_random(out,n); return 0; }
static void hex(const uint8_t *in, size_t n, char *out) {
    for(size_t i=0;i<n;++i) sprintf(out+2*i,"%02x",in[i]);
    out[2*n]=0;
}
static bool load(const char *name,char *out,size_t size) {
    return nvs_get_str(store,name,out,&size)==ESP_OK && size>1;
}
static void init_token(void) {
    if(!load("token",token,sizeof(token))) {
        uint8_t bytes[32]; esp_fill_random(bytes,32); hex(bytes,32,token);
        ESP_ERROR_CHECK(nvs_set_str(store,"token",token));
        ESP_ERROR_CHECK(nvs_commit(store));
    }
}
/* 旧的独立主机链路已经删除：启动时擦掉 NVS 里遗留的 cert/key，
 * 只保留标准 LAN 数据面的 cert81/key81 身份。旧私钥不再留在 Flash。 */
static void erase_legacy_identity(void) {
    bool erased=false;
    if(nvs_erase_key(store,"cert")==ESP_OK) erased=true;
    if(nvs_erase_key(store,"key")==ESP_OK) erased=true;
    if(erased) {
        const esp_err_t commit=nvs_commit(store);
        ESP_LOGW("XT_LEGACY","erased legacy cert/key from NVS commit=%s",esp_err_to_name(commit));
    }
}
// 标准 LAN 会话要求证书 CN == module_id（Pi 的 HotspotLanTransport 在指纹之后
// 还会校验 CN）。证书与私钥只在首次启动生成，私钥不出设备；指纹作为 pin_sha256
// 在每次 LinkIt 配置帧里上报。
static void init_identity(void) {
    if(!load("cert81",data_cert_pem,sizeof(data_cert_pem)) || !load("key81",data_key_pem,sizeof(data_key_pem))) {
        mbedtls_pk_context key; mbedtls_pk_init(&key);
        mbedtls_x509write_cert cert; mbedtls_x509write_crt_init(&cert);
        unsigned char serial[16];
        ESP_ERROR_CHECK(mbedtls_pk_setup(&key,mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)));
        ESP_ERROR_CHECK(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1,mbedtls_pk_ec(key),rng,NULL));
        ESP_ERROR_CHECK(mbedtls_pk_write_key_pem(&key,(unsigned char *)data_key_pem,sizeof(data_key_pem)));
        mbedtls_x509write_crt_set_version(&cert,MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&cert,MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&cert,&key); mbedtls_x509write_crt_set_issuer_key(&cert,&key);
        esp_fill_random(serial,sizeof(serial)); serial[0]=(serial[0]&0x7f)|1;
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_serial_raw(&cert,serial,sizeof(serial)));
        char name[32]; snprintf(name,sizeof(name),"CN=%u",(unsigned)XT_POGO_MODULE_ID);
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_subject_name(&cert,name));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_issuer_name(&cert,name));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_validity(&cert,"20260101000000","20560101000000"));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_basic_constraints(&cert,0,-1));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_set_key_usage(&cert,MBEDTLS_X509_KU_DIGITAL_SIGNATURE));
        ESP_ERROR_CHECK(mbedtls_x509write_crt_pem(&cert,(unsigned char *)data_cert_pem,sizeof(data_cert_pem),rng,NULL));
        ESP_ERROR_CHECK(nvs_set_str(store,"cert81",data_cert_pem)); ESP_ERROR_CHECK(nvs_set_str(store,"key81",data_key_pem));
        mbedtls_x509write_crt_free(&cert); mbedtls_pk_free(&key);
        ESP_ERROR_CHECK(nvs_commit(store));
    }
    mbedtls_x509_crt cert; mbedtls_x509_crt_init(&cert);
    ESP_ERROR_CHECK(mbedtls_x509_crt_parse(&cert,(unsigned char *)data_cert_pem,strlen(data_cert_pem)+1));
    uint8_t digest[32]; ESP_ERROR_CHECK(mbedtls_sha256(cert.raw.p,cert.raw.len,digest,0));
    hex(digest,32,data_pin); mbedtls_x509_crt_free(&cert);
    ESP_LOGI("XT_DATA","CN=%u pin=%s",(unsigned)XT_POGO_MODULE_ID,data_pin);
}
static cJSON *rpc(const cJSON *j, bool local);
// 数据通道单条业务 payload 上限 512 字节（§0.8.4）。USB 串口的完整 status
// 不受影响；数据通道只保留页面与入库实际消费的字段。动作响应（enable/disable/
// status/sync/record_*）以前直接回完整 status，600+ 字节会被宿主按
// INVALID_MESSAGE 丢弃，表现为页面点启用后弹「INVALID_MESSAGE」。
static void compact_status_for_data(cJSON *j) {
    // boot_id / revision 必须保留：插件的 enable/disable 用它做乐观并发校验。
    static const char *const kDropKeys[]={"app","ok","device_id","ip",
        "wifi_up","wifi_mode","record_epoch","lease_remaining_ms","seq"};
    for(size_t i=0;i<sizeof(kDropKeys)/sizeof(kDropKeys[0]);++i)
        cJSON_DeleteItemFromObject(j,kDropKeys[i]);
}
static void compact_data_result(cJSON *j) {
    if (!cJSON_IsObject(j)) return;
    const cJSON *ok = cJSON_GetObjectItemCaseSensitive(j, "ok");
    if (cJSON_IsBool(ok) && !cJSON_IsTrue(ok)) return;  // 错误对象本来就小，保留 ok=false。
    compact_status_for_data(j);
    char *text = cJSON_PrintUnformatted(j);
    bool dropped = false;
    while (text && strlen(text) > 460) {
        cJSON *events = cJSON_GetObjectItemCaseSensitive(j, "events");
        if (!cJSON_IsArray(events) || cJSON_GetArraySize(events) == 0) break;
        cJSON_DeleteItemFromArray(events, 0);
        dropped = true;
        free(text);
        text = cJSON_PrintUnformatted(j);
    }
    if (dropped) {
        cJSON_AddBoolToObject(j, "truncated", true);
        free(text);
        text = cJSON_PrintUnformatted(j);
    }
    if (text && strlen(text) > 512) {
        cJSON_DeleteItemFromObject(j, "events");
        free(text);
        text = cJSON_PrintUnformatted(j);
    }
    free(text);
}
// 共享数据面（module_data_service）把整条 data 事件交给这里，
// payload 是 base64 的 {"op":"status"|"enable"|"disable"}。解出来后交给
// rpc()，结果再作为一条 data 事件发回宿主。
static bool on_data_command(const char *event, const char *json, void *context) {
    (void)context;
    if (!event || strcmp(event, "data") != 0 || !json) return false;
    cJSON *outer = cJSON_Parse(json);
    const cJSON *encoded = outer ? cJSON_GetObjectItemCaseSensitive(outer, "payload") : NULL;
    if (!cJSON_IsString(encoded)) { cJSON_Delete(outer); return false; }
    const size_t encoded_length = strlen(encoded->valuestring);
    uint8_t *decoded = calloc(1, encoded_length + 1);
    size_t decoded_length = 0;
    bool ok = false;
    if (decoded && mbedtls_base64_decode(decoded, encoded_length, &decoded_length,
            (const unsigned char *)encoded->valuestring, encoded_length) == 0) {
        cJSON *command = cJSON_ParseWithLength((const char *)decoded, decoded_length);
        cJSON *result = NULL;
        if (cJSON_IsObject(command)) result = rpc(command, false);
        cJSON_Delete(command);
        if (!result) result = cJSON_CreateObject();
        compact_data_result(result);
        char *text = cJSON_PrintUnformatted(result);
        cJSON_Delete(result);
        if (text) {
            ok = module_data_service_publish((const uint8_t *)text, strlen(text)) == ESP_OK;
            free(text);
        }
    }
    free(decoded);
    cJSON_Delete(outer);
    return ok;
}
static cJSON *error(const char *why) {
    cJSON *j=cJSON_CreateObject(); cJSON_AddBoolToObject(j,"ok",false); cJSON_AddStringToObject(j,"error",why); return j;
}
static const char *str(const cJSON *j,const char *key) {
    const cJSON *v=cJSON_GetObjectItemCaseSensitive(j,key); return cJSON_IsString(v)?v->valuestring:NULL;
}
static bool identifier(const char *s) {
    if(!s || !s[0] || strlen(s)>64) return false;
    for(;*s;++s) if(!((*s>='a'&&*s<='z')||(*s>='A'&&*s<='Z')||(*s>='0'&&*s<='9')||*s=='-'||*s=='_')) return false;
    return true;
}
static bool number(const cJSON *j,const char *key,uint32_t *out) {
    const cJSON *v=cJSON_GetObjectItemCaseSensitive(j,key);
    if(!cJSON_IsNumber(v)||!isfinite(v->valuedouble)||v->valuedouble<0||v->valuedouble>UINT32_MAX||floor(v->valuedouble)!=v->valuedouble) return false;
    *out=(uint32_t)v->valuedouble; return true;
}
static cJSON *status(void) { // caller holds lock
    xt_tick(&state,esp_timer_get_time()/1000);
    cJSON *j=cJSON_CreateObject();
    cJSON_AddBoolToObject(j,"ok",true); cJSON_AddStringToObject(j,"schema","xiaotian.node.v2");
    cJSON_AddStringToObject(j,"app","xiaotian_io4_probe"); cJSON_AddStringToObject(j,"version",VERSION);
    cJSON_AddStringToObject(j,"device_id",device_id); cJSON_AddStringToObject(j,"boot_id",boot_id);
    cJSON_AddNumberToObject(j,"uptime_ms",esp_timer_get_time()/1000);
    cJSON_AddNumberToObject(j,"revision",state.revision); cJSON_AddBoolToObject(j,"enabled",state.enabled);
    cJSON_AddStringToObject(j,"mode",state.enabled?"monitoring":"standby");
    cJSON_AddNumberToObject(j,"gpio",4); cJSON_AddNumberToObject(j,"stable",state.stable);
    cJSON_AddStringToObject(j,"state",!state.enabled?"unknown":state.stable<0?"initializing":state.stable?"clear":"blocked");
    cJSON_AddNumberToObject(j,"changes",state.changes); cJSON_AddNumberToObject(j,"seq",state.seq);
    cJSON_AddBoolToObject(j,"recording",state.session[0]!=0); cJSON_AddNumberToObject(j,"record_epoch",state.record_epoch);
    cJSON_AddNumberToObject(j,"lease_remaining_ms",state.session[0]?state.lease_until_ms-esp_timer_get_time()/1000:0);
    cJSON_AddBoolToObject(j,"wifi_up",wifi_up); cJSON_AddStringToObject(j,"wifi_mode",setup_ap?"setup_ap":"station");
    xt_pogo_status_t p=xt_pogo_snapshot();
    cJSON *contact=cJSON_AddObjectToObject(j,"pogo");
    cJSON_AddNumberToObject(contact,"module_id",XT_POGO_MODULE_ID);
    cJSON_AddBoolToObject(contact,"ready",p.ready);
    cJSON_AddBoolToObject(contact,"wired",p.wired);
    cJSON_AddStringToObject(contact,"state",p.wired?"wired":p.ready?"waiting":"unavailable");
    cJSON_AddNumberToObject(contact,"rx_frames",p.rx_frames);
    cJSON_AddStringToObject(j,"ip",ip); return j;
}
static bool revision_matches(const cJSON *j) {
    uint32_t rev; const char *boot=str(j,"boot_id");
    return boot&&!strcmp(boot,boot_id)&&number(j,"if_revision",&rev)&&rev==state.revision;
}
static void restart_later(void *arg) { (void)arg; vTaskDelay(pdMS_TO_TICKS(500)); esp_restart(); }
static cJSON *rpc(const cJSON *j,bool local) {
    const char *op=str(j,"op"); if(!op) return error("missing_op");
    if(!strcmp(op,"set_wifi")) {
        if(!local) return error("usb_only");
        const char *ssid=str(j,"ssid"),*pass=str(j,"password");
        if(!ssid||!ssid[0]||strlen(ssid)>32||!pass||strlen(pass)<8||strlen(pass)>63) return error("require_wpa2_credentials");
        if(nvs_set_str(store,"ssid",ssid)!=ESP_OK||nvs_set_str(store,"wifi_pass",pass)!=ESP_OK||nvs_commit(store)!=ESP_OK) return error("nvs_write_failed");
        cJSON *r=cJSON_CreateObject(); cJSON_AddBoolToObject(r,"ok",true); cJSON_AddBoolToObject(r,"restarting",true);
        xTaskCreate(restart_later,"restart",2048,NULL,3,NULL); return r;
    }
    if(!strcmp(op,"provision")) {
        if(!local) return error("usb_only");
        cJSON *r=cJSON_CreateObject(); cJSON_AddBoolToObject(r,"ok",true);
        cJSON_AddStringToObject(r,"device_id",device_id); cJSON_AddStringToObject(r,"token",token);
        cJSON_AddStringToObject(r,"pin_sha256",data_pin);
        cJSON_AddNumberToObject(r,"lan_port",CONFIG_APP_PI_DATA_PORT);
        xSemaphoreTake(lock,portMAX_DELAY);
        /* setup AP 的 192.168.4.1 只有连上模块自身的 AP 才可达，不是宿主热点下的 LAN 地址。 */
        const bool lan_up=wifi_up&&!setup_ap; char lan_address[20]; snprintf(lan_address,sizeof(lan_address),"%s",ip);
        xSemaphoreGive(lock);
        if(lan_up&&strcmp(lan_address,"0.0.0.0")!=0) cJSON_AddStringToObject(r,"lan_address",lan_address);
        if(setup_ap) { cJSON_AddStringToObject(r,"setup_ssid",device_id); cJSON_AddStringToObject(r,"setup_password",setup_pass); }
        return r;
    }
    xSemaphoreTake(lock,portMAX_DELAY); xt_tick(&state,esp_timer_get_time()/1000);
    cJSON *r=NULL;
    if(!strcmp(op,"status")) r=status();
    else if(!strcmp(op,"enable")||!strcmp(op,"disable")) {
        if(!revision_matches(j)) r=error("stale_revision_or_boot");
        else { if(!strcmp(op,"enable")) xt_enable(&state,esp_timer_get_time()); else xt_disable(&state); r=status(); }
    } else if(!strcmp(op,"record_start")||!strcmp(op,"record_keepalive")||!strcmp(op,"record_stop")||!strcmp(op,"events")) {
        const char *owner=str(j,"owner"),*session=str(j,"session"),*boot=str(j,"boot_id");
        if(!identifier(owner)||!identifier(session)) r=error("invalid_owner_or_session");
        else if(!boot||strcmp(boot,boot_id)) r=error("stale_boot");
        else if(!strcmp(op,"record_start")) {
            if(!xt_record_start(&state,owner,session,esp_timer_get_time()/1000)) r=error("disabled_or_other_session_active"); else r=status();
        } else if(!strcmp(owner,state.owner)&&!strcmp(session,state.session)&&state.session[0]) {
            if(!strcmp(op,"record_stop")) { xt_record_stop(&state); r=status(); }
            else if(!strcmp(op,"record_keepalive")) { xt_record_keepalive(&state,owner,session,esp_timer_get_time()/1000); r=status(); }
            else {
                uint32_t after;
                if(!number(j,"after_seq",&after)) r=error("invalid_after_seq");
                else {
                    r=status(); cJSON *events=cJSON_AddArrayToObject(r,"events"); const xt_event_t *oldest=xt_event_at(&state,0);
                    cJSON_AddBoolToObject(r,"gap",oldest&&after&&after<oldest->seq-1);
                    cJSON_AddNumberToObject(r,"buffer_capacity",XT_EVENT_CAPACITY);
                    for(unsigned i=0;i<state.count;++i) {
                        const xt_event_t *e=xt_event_at(&state,i); if(e->seq<=after) continue;
                        cJSON *v=cJSON_CreateObject(); cJSON_AddStringToObject(v,"event",e->event);
                        cJSON_AddNumberToObject(v,"seq",e->seq); cJSON_AddNumberToObject(v,"stable",e->stable);
                        cJSON_AddNumberToObject(v,"changes",e->changes); cJSON_AddNumberToObject(v,"uptime_ms",e->uptime_ms);
                        cJSON_AddNumberToObject(v,"record_epoch",e->record_epoch); cJSON_AddItemToArray(events,v);
                    }
                }
            }
        } else r=error("session_expired_or_mismatch");
    } else r=error("unknown_op");
    xSemaphoreGive(lock); return r;
}
static void print_json(cJSON *j) {
    char *text=cJSON_PrintUnformatted(j); if(text) { puts(text); fflush(stdout); free(text); } cJSON_Delete(j);
}
static void wifi_event(void *arg,esp_event_base_t base,int32_t id,void *data) {
    (void)arg;
    if(base==WIFI_EVENT&&id==WIFI_EVENT_STA_START) esp_wifi_connect();
    if(base==WIFI_EVENT&&id==WIFI_EVENT_STA_DISCONNECTED) {
        xSemaphoreTake(lock,portMAX_DELAY); wifi_up=false; snprintf(ip,sizeof(ip),"0.0.0.0");
#if XT_HOTSPOT_PACKAGE
        snprintf(gateway,sizeof(gateway),"0.0.0.0");
#endif
        xt_record_stop(&state); xSemaphoreGive(lock);
    }
    if(base==IP_EVENT&&id==IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e=data; xSemaphoreTake(lock,portMAX_DELAY);
        snprintf(ip,sizeof(ip),IPSTR,IP2STR(&e->ip_info.ip)); wifi_up=true;
#if XT_HOTSPOT_PACKAGE
        snprintf(gateway,sizeof(gateway),IPSTR,IP2STR(&e->ip_info.gw));
#endif
        xSemaphoreGive(lock);
        wifi_ready_pending=true;
    }
}
static void init_wifi(void) {
    ESP_ERROR_CHECK(esp_netif_init()); ESP_ERROR_CHECK(esp_event_loop_create_default());
    char ssid[33]={0},pass[65]={0};
    setup_ap=!(load("ssid",ssid,sizeof(ssid))&&load("wifi_pass",pass,sizeof(pass)));
    if(setup_ap) esp_netif_create_default_wifi_ap(); else esp_netif_create_default_wifi_sta();
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT(); ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,wifi_event,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,wifi_event,NULL));
    wifi_config_t cfg={0};
    if(setup_ap) {
        if(!load("ap_pass",setup_pass,sizeof(setup_pass))) {
            uint8_t bytes[8]; bootloader_random_enable(); esp_fill_random(bytes,8); bootloader_random_disable(); hex(bytes,8,setup_pass);
            ESP_ERROR_CHECK(nvs_set_str(store,"ap_pass",setup_pass)); ESP_ERROR_CHECK(nvs_commit(store));
        }
        snprintf((char *)cfg.ap.ssid,sizeof(cfg.ap.ssid),"%s",device_id);
        snprintf((char *)cfg.ap.password,sizeof(cfg.ap.password),"%s",setup_pass);
        cfg.ap.ssid_len=strlen(device_id); cfg.ap.max_connection=2; cfg.ap.channel=6; cfg.ap.authmode=WIFI_AUTH_WPA2_PSK;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP)); ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP,&cfg));
        snprintf(ip,sizeof(ip),"192.168.4.1"); wifi_up=true;
    } else {
        memcpy(cfg.sta.ssid,ssid,strlen(ssid)); memcpy(cfg.sta.password,pass,strlen(pass));
        cfg.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK; cfg.sta.pmf_cfg.capable=true;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA)); ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&cfg));
    }
    ESP_ERROR_CHECK(esp_wifi_start()); ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
}
static void serial_task(void *arg) {
    (void)arg; char line[1024]; size_t used=0; bool overflow=false;
    for(;;) {
        uint8_t ch; if(uart_read_bytes(UART_NUM_0,&ch,1,pdMS_TO_TICKS(100))!=1) continue;
        if(ch=='\n') {
            line[used]=0;
            if(overflow) print_json(error("serial_line_too_long"));
            else if(used) {
                cJSON *j=cJSON_ParseWithLengthOpts(line,used+1,NULL,true);
                cJSON *r=cJSON_IsObject(j)?rpc(j,true):error("invalid_json");
                const char *id=str(j,"request_id"); if(id&&strlen(id)<=64) cJSON_AddStringToObject(r,"request_id",id);
                cJSON_Delete(j); print_json(r);
            }
            used=0; overflow=false;
        } else if(ch!='\r') { if(used<sizeof(line)-1) line[used++]=(char)ch; else overflow=true; }
    }
}
static void sampling_task(void *arg) {
    (void)arg;
    for(;;) {
        xSemaphoreTake(lock,portMAX_DELAY); xt_tick(&state,esp_timer_get_time()/1000);
        if(state.enabled) xt_sample(&state,gpio_get_level(GPIO_NUM_4),esp_timer_get_time());
        xSemaphoreGive(lock); vTaskDelay(pdMS_TO_TICKS(1));
    }
}
/* LinkIt 配置帧（0x03）每次发送前由 pogo_service 调用：按当前状态重建
 * module-transport-v1。LAN 地址由本应用自己的 Wi-Fi 事件维护；BLE 字段只在
 * BLE/双模构建上报，LAN-only 固件不出现。 */
static size_t build_transport_config(char *buffer,size_t capacity) {
    if(!buffer||capacity<2) return 0;
    cJSON *j=cJSON_CreateObject();
    if(!j) return 0;
    cJSON_AddStringToObject(j,"schema","module-transport-v1");
    cJSON_AddStringToObject(j,"transport_mode",XT_TRANSPORT_MODE);
    cJSON_AddStringToObject(j,"package_transport",XT_PACKAGE_TRANSPORT);
    cJSON_AddStringToObject(j,"module_instance",device_id);
    cJSON_AddStringToObject(j,"pin_sha256",data_pin);
    cJSON_AddStringToObject(j,"boot_id",boot_id);
#if XT_TRANSPORT_HAS_BLE
    cJSON_AddStringToObject(j,"ble_name",CONFIG_APP_PI_DATA_BLE_NAME);
    cJSON_AddStringToObject(j,"ble_address",ble_address);
    cJSON_AddBoolToObject(j,"ble_key_ready",module_data_service_ble_key_ready());
#endif
    char lan_address[20]; bool lan_up;
    xSemaphoreTake(lock,portMAX_DELAY);
    /* 只上报 STA 从 Pi 热点取得的地址；setup AP 的 192.168.4.1 宿主并不可达。 */
    snprintf(lan_address,sizeof(lan_address),"%s",ip); lan_up=wifi_up&&!setup_ap;
    xSemaphoreGive(lock);
    if(lan_up&&strcmp(lan_address,"0.0.0.0")!=0) {
        cJSON_AddStringToObject(j,"lan_address",lan_address);
        cJSON_AddNumberToObject(j,"lan_port",CONFIG_APP_PI_DATA_PORT);
    }
    char *text=cJSON_PrintUnformatted(j); cJSON_Delete(j);
    size_t length=0;
    if(text) {
        const size_t text_length=strlen(text);
        if(text_length<capacity) { memcpy(buffer,text,text_length+1); length=text_length; }
        free(text);
    }
    return length;
}
#if XT_HOTSPOT_PACKAGE
static bool package_http_started;
/* BLE-only 的业务会话留在 BLE，插件包改走 Pi 热点上的只读 HTTP（4581）。
 * 只在 Wi-Fi 取得地址后启动；允许的对端是 Kconfig 覆盖值，否则当前网关。 */
static void start_hotspot_package_http(void) {
    if(package_http_started) return;
    char peer[20];
    xSemaphoreTake(lock,portMAX_DELAY);
    snprintf(peer,sizeof(peer),"%s",CONFIG_APP_PI_DATA_GATEWAY[0]?CONFIG_APP_PI_DATA_GATEWAY:gateway);
    xSemaphoreGive(lock);
    if(peer[0]==0||strcmp(peer,"0.0.0.0")==0) {
        ESP_LOGW("XT_DATA","hotspot package HTTP not started: no gateway/config peer yet");
        return;
    }
    const esp_err_t err=module_data_service_start_package_http(CONFIG_APP_PI_PACKAGE_HTTP_PORT,peer);
    if(err==ESP_OK) {
        package_http_started=true;
        ESP_LOGI("XT_DATA","hotspot package HTTP ready on port %u",(unsigned)CONFIG_APP_PI_PACKAGE_HTTP_PORT);
    } else ESP_LOGW("XT_DATA","hotspot package HTTP start failed: %s",esp_err_to_name(err));
}
#endif
void app_main(void) {
    setvbuf(stdout,NULL,_IONBF,0); ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("xiaotian2",NVS_READWRITE,&store));
    lock=xSemaphoreCreateMutex(); assert(lock); xt_init(&state);
    uint8_t mac[6]; ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA));
    snprintf(device_id,sizeof(device_id),"xiaotian-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    gpio_config_t input={.pin_bit_mask=1ULL<<4,.mode=GPIO_MODE_INPUT,.pull_up_en=GPIO_PULLUP_ENABLE,
        .pull_down_en=GPIO_PULLDOWN_DISABLE,.intr_type=GPIO_INTR_DISABLE}; ESP_ERROR_CHECK(gpio_config(&input));
    erase_legacy_identity();
    init_wifi(); // Start radio entropy before generating identity material.
    init_token();
    // 必须在 xt_pogo_start() 之前生成 CN=81 身份和本次启动的 boot_id：
    // module-transport-v1 在每次配置帧里上报 pin_sha256、boot_id 与 BLE 字段。
    init_identity();
    uint8_t boot[16]; esp_fill_random(boot,16); hex(boot,16,boot_id);
#if XT_TRANSPORT_HAS_BLE
    uint8_t ble_mac[6]; ESP_ERROR_CHECK(esp_read_mac(ble_mac,ESP_MAC_BT));
    snprintf(ble_address,sizeof(ble_address),"%02x:%02x:%02x:%02x:%02x:%02x",
             ble_mac[0],ble_mac[1],ble_mac[2],ble_mac[3],ble_mac[4],ble_mac[5]);
#endif
    ESP_ERROR_CHECK(xt_pogo_start(build_transport_config)); // UART-only SDK; Wi-Fi stays owned by this application.
    // 数据面走共享组件（与花盆同一套）：TLS 服务端、session 协商、
    // package_get/package_chunk、BLE 分包都在里面。身份仍是本机 NVS 生成的
    // CN=81 证书——必须在第一次 accept 之前注入。
    module_data_tls_set_identity(data_cert_pem, data_key_pem, data_pin);
    module_data_service_set_package_reader(embedded_package_read,NULL);
    const module_data_config_t data_cfg={.module_id=XT_POGO_MODULE_ID,.module_instance=device_id,
        .token=token,.port=CONFIG_APP_PI_DATA_PORT,.module_type=NULL,.display_name=NULL,
        .boot_id=XT_TRANSPORT_HAS_BLE?boot_id:NULL};
#if XT_TRANSPORT_BLE_ONLY
    const esp_err_t data_err=module_data_service_start_ble_only(&data_cfg,on_data_command,NULL,CONFIG_APP_PI_DATA_BLE_NAME);
    if(data_err==ESP_OK) {
        if(module_data_service_ble_key_ready()) ESP_LOGI("XT_DATA","BLE-only service started; session key already provisioned");
        else {
            // 未配对：临时打开 LAN 配对入口，配对成功后共享服务自动关闭监听。
            const esp_err_t pairing_err=module_data_service_start_pairing();
            if(pairing_err==ESP_OK) ESP_LOGI("XT_DATA","LAN pairing entry open on port %u until BLE session key is written",(unsigned)CONFIG_APP_PI_DATA_PORT);
            else ESP_LOGW("XT_DATA","LAN pairing entry start failed: %s",esp_err_to_name(pairing_err));
        }
    } else ESP_LOGW("XT_DATA","BLE-only data service start failed: %s",esp_err_to_name(data_err));
#else
    const esp_err_t data_err=module_data_service_start(&data_cfg,on_data_command,NULL);
    if(data_err!=ESP_OK) ESP_LOGW("XT_DATA","module data service start failed: %s",esp_err_to_name(data_err));
#if XT_TRANSPORT_HAS_BLE
    else {
        const esp_err_t ble_err=module_data_service_start_ble(CONFIG_APP_PI_DATA_BLE_NAME);
        if(ble_err!=ESP_OK) ESP_LOGW("XT_DATA","BLE GATT start failed: %s",esp_err_to_name(ble_err));
    }
#endif
#endif
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,2048,0,0,NULL,0));
    assert(xTaskCreate(serial_task,"usb_console",8192,NULL,3,NULL)==pdPASS);
    assert(xTaskCreate(sampling_task,"ir_sample",3072,NULL,4,NULL)==pdPASS);
    printf("{\"event\":\"NODE_READY\",\"version\":\"" VERSION "\",\"enabled\":false,"
           "\"transport_mode\":\"%s\",\"package_transport\":\"%s\"}\n",XT_TRANSPORT_MODE,XT_PACKAGE_TRANSPORT);
    int tick=0;
    for(;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if(wifi_ready_pending) {
            wifi_ready_pending=false;
            char ready_ip[20];
            xSemaphoreTake(lock,portMAX_DELAY);
            snprintf(ready_ip,sizeof(ready_ip),"%s",ip);
            xSemaphoreGive(lock);
            printf("{\"event\":\"WIFI_READY\",\"ip\":\"%s\"}\n",ready_ip);
#if !XT_TRANSPORT_BLE_ONLY
            // Wi-Fi 重连拿到地址后重新广播 _orpi-module._tcp（共享服务不会自动重播）。
            module_data_service_refresh_mdns();
#endif
#if XT_HOTSPOT_PACKAGE
            start_hotspot_package_http();
#endif
        }
#if XT_HOTSPOT_PACKAGE
        if(!wifi_up&&package_http_started) {
            module_data_service_stop_package_http(); package_http_started=false;
        }
#endif
        xSemaphoreTake(lock,portMAX_DELAY);
        cJSON *j=status(); cJSON_AddStringToObject(j,"event","STATUS"); xSemaphoreGive(lock); print_json(j);
        {
            xSemaphoreTake(lock,portMAX_DELAY);
            cJSON *s=status();
            compact_status_for_data(s);
            char *text=cJSON_PrintUnformatted(s); cJSON_Delete(s);
            xSemaphoreGive(lock);
            if(text) {
                // 未就绪时返回 ESP_ERR_INVALID_STATE，主循环直接忽略即可。
                module_data_service_publish((const uint8_t *)text, strlen(text));
                free(text);
            }
        }
        if(++tick%3==0&&!setup_ap&&!wifi_up) esp_wifi_connect();
    }
}
