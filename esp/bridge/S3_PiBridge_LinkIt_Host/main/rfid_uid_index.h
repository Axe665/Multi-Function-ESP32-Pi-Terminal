#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// 桥板侧 UID 索引派生。算法与域标签必须与宿主
// pi_terminal/src/protocol/uid_index.cpp 逐字节一致：
//
//   index = HMAC-SHA256(key, "p0-rfid-index-v1" || u8(uid_len) || rawUid)
//
// - 输入是 RC522 读到的原始 UID 字节，长度只能是 4 / 7 / 10。
// - 输出固定 32 字节；原始 UID 不转 hex，不落盘，不进日志。
// - 密钥由宿主经 PBR1 加密通道下发，只存在于本模块的 RAM。密钥缺失时调用方
//   不得产生刷卡事件（失败关闭）。
bool rfid_uid_index(const uint8_t key[32], const uint8_t *uid, size_t uid_len,
                    uint8_t out[32]);

// 32 字节索引 → 64 位小写 hex + NUL。
bool rfid_uid_index_hex(const uint8_t index[32], char out[65]);
