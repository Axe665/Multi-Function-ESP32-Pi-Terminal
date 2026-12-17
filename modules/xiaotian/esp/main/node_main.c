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
#include "cJSON.h"
#include "node_state.h"
#include "pogo_service.h"
#include "module_data_service.h"
#if CONFIG_BT_ENABLED
#include "module_data_ble_gatt.h"
#endif
#include "module_transport_runtime.h"
#include "linkit_pins.h"
#include "mbedtls/base64.h"

#define VERSION "2.1.3"

/* 四种传输模式与 module-transport-v1 上报已统一到共享传输运行时
 * （esp/shared/module_transport_runtime）；本文件保留啸天业务状态机、
 * USB 串口命令、采样与红外记录逻辑。 */

static xt_state_t state;
static SemaphoreHandle_t lock;
static nvs_handle_t store;
static char device_id[32], boot_id[33], token[65];
static char data_pin[65];
static char ip[20]="0.0.0.0", setup_pass[24];
/* 当前 STA 网关（Pi 热点），供 BLE-only 热点包 HTTP 校验允许对端。 */
static char gateway[20]="0.0.0.0";

// 插件包内嵌（EMBED_FILES 生成的 _binary_* 符号）。宿主的 install 流程会走
// package_get/package_chunk 把这两个文件拉过去，再按 ed25519 签名校验安装。
extern const uint8_t _binary_embedded_package_json_start[];
extern const uint8_t _binary_embedded_package_json_end[];
extern const uint8_t _binary_embedded_package_tar_zst_start[];
extern const uint8_t _binary_embedded_package_tar_zst_end[];

static const module_transport_package_assets_t s_package_assets = {
    .json_start = _binary_embedded_package_json_start,
    .json_end = _binary_embedded_package_json_end,
    .archive_start = _binary_embedded_package_tar_zst_start,
    .archive_end = _binary_embedded_package_tar_zst_end,
};

static bool wifi_up, setup_ap;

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
#if CONFIG_BT_ENABLED
    cJSON_AddNumberToObject(j,"ble_restarts",module_data_ble_gatt_restart_count());
#endif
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
        snprintf(gateway,sizeof(gateway),"0.0.0.0");
        xt_record_stop(&state); xSemaphoreGive(lock);
    }
    if(base==IP_EVENT&&id==IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e=data; xSemaphoreTake(lock,portMAX_DELAY);
        snprintf(ip,sizeof(ip),IPSTR,IP2STR(&e->ip_info.ip)); wifi_up=true;
        snprintf(gateway,sizeof(gateway),IPSTR,IP2STR(&e->ip_info.gw));
        xSemaphoreGive(lock);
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
/* WiFi 适配：啸天的 AP/STA 配网、NVS 凭据与 Wi-Fi 事件仍由本应用维护；
 * 运行时统一负责 LAN 就绪判定、重连节奏、mDNS 重播与热点包 HTTP 的启动/撤销。 */
static bool wifi_adapter_lan_ready(void *context, char *buffer, size_t capacity) {
    (void)context;
    if (!buffer || capacity < 8) return false;
    buffer[0] = '\0';
    xSemaphoreTake(lock, portMAX_DELAY);
    /* 只上报 STA 从 Pi 热点取得的地址；setup AP 的 192.168.4.1 宿主不可达。 */
    const bool ready = wifi_up && !setup_ap && strcmp(ip, "0.0.0.0") != 0;
    if (ready) snprintf(buffer, capacity, "%s", ip);
    xSemaphoreGive(lock);
    return ready;
}
static void wifi_adapter_retry(void *context) {
    (void)context;
    if (!setup_ap && !wifi_up) esp_wifi_connect();
}
static bool wifi_adapter_package_peer(void *context, char *buffer, size_t capacity) {
    (void)context;
    if (!buffer || capacity < 8) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    snprintf(buffer, capacity, "%s",
             CONFIG_APP_PI_DATA_GATEWAY[0] ? CONFIG_APP_PI_DATA_GATEWAY : gateway);
    xSemaphoreGive(lock);
    return true;
}
static const module_transport_wifi_ops_t s_wifi_ops = {
    .lan_ready = wifi_adapter_lan_ready,
    .retry = wifi_adapter_retry,
    .package_peer = wifi_adapter_package_peer,
};
static void on_lan_ready(const char *address, void *context) {
    (void)context;
    /* 运行时的恢复任务上下文打印，不占用 esp_event 回调临界区。 */
    printf("{\"event\":\"WIFI_READY\",\"ip\":\"%s\"}\n", address ? address : "");
}
static const module_transport_linkit_config_t s_linkit_config = {
    .det_gpio = POGO_PIN_DET,
    .config_cmd_id = 0x03,
    .config_interval_ms = 1000,
};
void app_main(void) {
    setvbuf(stdout,NULL,_IONBF,0); ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("xiaotian2",NVS_READWRITE,&store));
    lock=xSemaphoreCreateMutex(); assert(lock); xt_init(&state);
    uint8_t mac[6]; ESP_ERROR_CHECK(esp_read_mac(mac,ESP_MAC_WIFI_STA));
    snprintf(device_id,sizeof(device_id),"xiaotian-%02x%02x%02x%02x%02x%02x",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    gpio_config_t input={.pin_bit_mask=1ULL<<4,.mode=GPIO_MODE_INPUT,.pull_up_en=GPIO_PULLUP_ENABLE,
        .pull_down_en=GPIO_PULLDOWN_DISABLE,.intr_type=GPIO_INTR_DISABLE}; ESP_ERROR_CHECK(gpio_config(&input));
    erase_legacy_identity();
    /* 保持既有初始化顺序：先打开射频（提供随机源），再生成 token/身份。 */
    init_wifi();
    init_token();

    const module_transport_runtime_config_t runtime_config = {
        .mode = module_transport_mode_from_kconfig(),
        .package_transport = module_transport_package_from_kconfig(),
        .data_service_enabled = true,
        /* 历史兼容：啸天 LAN-only 也上报 boot_id（宿主允许，规格中 BLE 必填）。 */
        .report_boot_id_in_lan = true,
        .module_id = XT_POGO_MODULE_ID,
        .module_instance = device_id,
        .token = token,
        .data_port = (uint16_t)CONFIG_APP_PI_DATA_PORT,
#if defined(CONFIG_APP_PI_PACKAGE_HTTP_PORT)
        .package_http_port = (uint16_t)CONFIG_APP_PI_PACKAGE_HTTP_PORT,
#else
        .package_http_port = 0,
#endif
        .ble_name = CONFIG_APP_PI_DATA_BLE_NAME,
        .identity_nvs_namespace = "xiaotian2",
        .identity_cert_key = "cert81",
        .identity_key_key = "key81",
        .package_reader = module_transport_package_read,
        .package_reader_context = (void *)&s_package_assets,
        .command_callback = on_data_command,
        .command_context = NULL,
        .linkit = &s_linkit_config,
        .wifi = &s_wifi_ops,
        .on_lan_ready = on_lan_ready,
        .callback_context = NULL,
        .recovery_interval_ms = 1000,
    };
    /* 运行时在 init 阶段生成/加载 CN=81 身份与 boot_id（此时 init_wifi 已打开
     * 射频）；必须在 LinkIt 和数据面启动之前。 */
    ESP_ERROR_CHECK(module_transport_runtime_init(&runtime_config));
    snprintf(boot_id,sizeof(boot_id),"%s",module_transport_runtime_boot_id());
    snprintf(data_pin,sizeof(data_pin),"%s",module_transport_runtime_pin_sha256());
    /* DET/LinkIt、LAN/BLE/双模数据面、BLE-only 配对入口、mDNS、热点包 HTTP
     * 与重连恢复都由共享运行时统一启动。 */
    ESP_ERROR_CHECK(module_transport_runtime_start());

    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,2048,0,0,NULL,0));
    assert(xTaskCreate(serial_task,"usb_console",8192,NULL,3,NULL)==pdPASS);
    assert(xTaskCreate(sampling_task,"ir_sample",3072,NULL,4,NULL)==pdPASS);
    printf("{\"event\":\"NODE_READY\",\"version\":\"" VERSION "\",\"enabled\":false,"
           "\"transport_mode\":\"%s\",\"package_transport\":\"%s\"}\n",
           module_transport_mode_name(module_transport_mode_from_kconfig()),
           module_transport_package_name(module_transport_package_from_kconfig()));
    bool auto_watch_wired = false;
    for(;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        const xt_pogo_status_t pogo_now = xt_pogo_snapshot();
        xSemaphoreTake(lock,portMAX_DELAY);
        // 插入底座（pogo 触点由拔开变为吸附）时自动开始监测；上电时已经
        // 插在底座上也算一次插入。用户手动停用后保持停用，直到下一次
        // 拔出再插入，不每秒把状态改回来。
        if (pogo_now.wired && !auto_watch_wired) xt_enable(&state, esp_timer_get_time());
        auto_watch_wired = pogo_now.wired;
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
    }
}
