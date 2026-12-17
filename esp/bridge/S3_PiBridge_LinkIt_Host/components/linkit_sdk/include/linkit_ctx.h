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

/* v2.1 运行态接收队列长度。一次 poll 至少可能同时收到配置帧和心跳帧，
 * 4 帧足够覆盖短突发，同时内存开销可控（2 槽 × 4 帧）。 */
#define LINKIT_V21_RX_QUEUE_LEN 4U

/* legacy 固定长度帧解析器（高速 UART 用）。必须 per-slot：
 * 两槽共用一份时，字节流交错会让帧边界错位，reset() 还会清掉另一槽的半包。 */
typedef struct {
    uint8_t buf[sizeof(linkit_data_t)];
    uint8_t pos;
    bool in_frame;
    uint32_t last_byte_ms;
} linkit_rx_parser_t;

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

    /* v2.1 帧解析（一槽一套，互不干扰）。
     * 解析器回调里一次 poll 可能连续解出配置帧和心跳帧，单接收槽会让后到帧
     * 覆盖前到帧（花盆旧固件 0x03 配置帧 + 0x7E 心跳紧邻发送时模块 config
     * 永远无法生效）。这里用小的有界环形队列，按到达顺序交给应用层。 */
    linkit_parser_t v21_parser;
    bool v21_parser_ready;
    linkit_rx_frame_t v21_rx_queue[LINKIT_V21_RX_QUEUE_LEN];
    uint8_t v21_rx_head;
    uint8_t v21_rx_tail;
    uint8_t v21_rx_count;
    uint32_t v21_rx_dropped;
    uint32_t v21_rx_frame_count;
    uint16_t v21_tx_seq;
    uint8_t local_module_id;

    /* legacy 固定长度帧解析器（高速 UART 用），同样必须 per-slot：
     * 共用一份时两槽字节流交错会让帧边界错位，reset() 还会清掉另一槽的半包。 */
    linkit_rx_parser_t rx_parser;

    /* 人工断联后的再次吸附门控 */
    bool manual_wait_reattach;
    bool manual_det_removed_seen;
    bool detless_wired;

    /* 对端身份 */
    uint8_t peer_mac[6];
    char peer_module_type[LINKIT_MODULE_TYPE_LEN];

    /* UART 通道状态（transport 层用） */
    bool uart_online;

    /* 轮询节流与看门狗时间戳。
     * 这些字段原先散在 linkit_process() 里做函数内 static，双槽共用同一份：
     * 槽 0 每秒刷新 last_fallback_poll_ms，槽 1 就永远判不到
     * "now - last_fallback_poll_ms >= cooldown*2"，被槽 0 饿死、一次重试都轮不到。
     * 必须 per-slot。 */
    uint32_t last_poll_ms;
    /* 最后一次"解出合法帧"的时刻，WIRED 看门狗只认它。
     * 不能用"收到任意字节"续命：模块拔掉后 RX 引脚悬空，2 Mbps 采样下会持续
     * 产生随机字节，那样 WIRED 永不超时，detach 永远发不出去。 */
    uint32_t last_valid_data_ms;
    /* 最后一次"收到任意字节"的时刻，只用于诊断日志（区分"没数据"和"有噪声没帧"）。 */
    uint32_t last_rx_byte_ms;
    uint32_t last_wired_enter_ms;
    uint32_t last_wait_log_ms;
    uint32_t last_fallback_poll_ms;
    uint32_t last_ka_ms;
    /* 握手重试计数：每 3 轮用一次高速波特率探测。
     * 模块热插拔后没断电，会停在 2 Mbps，115200 的 WHO? 它听不懂；
     * 交替探测能立刻命中，不必等它静默 800ms 回落。 */
    uint32_t hs_retry_count;
    bool wired_stream_confirmed;

    /* DET 去抖状态（同样必须 per-slot）。
     * 共享时槽 0（未插模块）每轮把 det_stable_inserted 刷成 false，
     * 槽 1 插上后永远等不到"稳定插入"，表现为热插拔后不重连。 */
    uint32_t det_last_change_ms;
    bool det_stable_inserted;
    bool det_prev_raw;
    bool det_inited;
    /* DET 是否曾经读到过"插入"（低电平）。
     * 用来区分"DET 线没接（恒高）"和"真拔出了"：
     * 只有曾经读到过低电平，后续读高才算拔出。 */
    bool det_ever_low;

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
