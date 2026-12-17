#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*module_data_ble_rx_cb_t)(const uint8_t *payload, size_t length, void *context);
typedef void (*module_data_ble_disconnect_cb_t)(void *context);

// UUIDs are fixed by the module platform BLE data protocol.
esp_err_t module_data_ble_gatt_start(const char *device_name,
                                     module_data_ble_rx_cb_t receive,
                                     void *context);
void module_data_ble_gatt_stop(void);
bool module_data_ble_gatt_send(const uint8_t *payload, size_t length);
bool module_data_ble_gatt_send_callback(const uint8_t *payload, size_t length, void *context);
// 链路断开时在 BLE 接收任务里回调（不阻塞 NimBLE host context）；数据服务用它
// 清掉仍在 BLE lane 上的业务会话，避免重连后周期业务包抢在挑战-响应之前发出。
void module_data_ble_gatt_set_disconnect_callback(module_data_ble_disconnect_cb_t callback,
                                                  void *context);
// 自愈重启次数（诊断用）：断链/长时间无连接触发的 NimBLE GATT 服务重启计数。
uint32_t module_data_ble_gatt_restart_count(void);
