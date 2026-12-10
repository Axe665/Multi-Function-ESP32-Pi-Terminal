/**
 * @file linkit_ctx.h
 * @brief 每个模块槽一份的 LINKIT 运行上下文（SDK 内部头）。
 *
 * 背景：桥板要同时带两个模块槽时，握手进度、帧解析器、对端身份都不能再共用
 * 一份全局状态。这里把原来散落在 linkit_core.c / linkit_transport_uart.c 里的
 * per-slot 状态收进一个结构体；SPI 总线、RC522 这类桥板级资源仍留在全局。
 *
 * 兼容策略：linkit_ctx_t 显式版本（linkit_ctx_*）是给双槽用的新入口；
 * 老的 linkit_* API 继续把状态落在默认上下文上，现有调用方不用改。
 */
#ifndef LINKIT_CTX_H
#define LINKIT_CTX_H

#include <stdbool.h>
#include <stdint.h>

#include "linkit.h"
#include "linkit_config.h"
#include "linkit_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 运行上下文：一个模块槽一份。字段布局对应原 core.c 里的全局状态。
 *  linkit_ctx_t 的前向 typedef 在 linkit.h 里，避免两处重复定义。 */
struct linkit_ctx {
    linkit_host_config_t config;   /* 本槽的串口端口/引脚/DET/协议参数 */
    linkit_role_t role;
    bool installed;
    bool espnow_enabled;
    bool handshake_done;

    linkit_state_t state;
    linkit_data_t last_data;
    bool has_new_data;
    linkit_mode_cfg_t mode_cfg;

    /* v2.1 帧解析（一槽一套，互不干扰） */
    linkit_parser_t v21_parser;
    bool v21_parser_ready;
    linkit_rx_frame_t v21_rx_frame;
    bool v21_has_rx_frame;
    uint32_t v21_rx_frame_count;
    uint16_t v21_tx_seq;
    uint8_t local_module_id;

    /* 人工断联后的再次吸附门控 */
    bool manual_wait_reattach;
    bool manual_det_removed_seen;
    bool detless_wired;

    /* 对端身份 */
    uint8_t peer_mac[6];
    char peer_module_type[LINKIT_MODULE_TYPE_LEN];

    /* UART 通道状态（transport 层用） */
    bool uart_online;

    /* 桥板侧槽号，只用于日志；SDK 协议本身不依赖它 */
    int slot_id;
};

/** 当前活动上下文（单线程轮询下由 *_ctx_* 入口切换）。 */
linkit_ctx_t *linkit_ctx_current(void);

/** 默认上下文：旧 linkit_* API 的状态落在这里。 */
linkit_ctx_t *linkit_ctx_default(void);

/** 切到指定上下文；传 NULL 恢复默认。 */
void linkit_ctx_select(linkit_ctx_t *ctx);

/** 初始化一个上下文的默认值（创建后必须先调用）。 */
void linkit_ctx_apply_defaults(linkit_ctx_t *ctx, const linkit_host_config_t *config);

#ifdef __cplusplus
}
#endif

#endif /* LINKIT_CTX_H */
