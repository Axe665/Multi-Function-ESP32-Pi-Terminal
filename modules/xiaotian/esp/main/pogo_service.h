#pragma once
#include <stdbool.h>
#include <stdint.h>

#define XT_POGO_MODULE_ID 0x51u
typedef struct { bool ready, wired; uint32_t rx_frames; } xt_pogo_status_t;

/* LinkIt 控制面（DET 释放、设备安装、0x03 module-transport-v1 配置帧）
 * 已统一到 esp/shared/module_transport_runtime；本文件只暴露啸天业务状态
 * 需要的链路快照，不再自己安装或轮询 LinkIt。 */
xt_pogo_status_t xt_pogo_snapshot(void);
