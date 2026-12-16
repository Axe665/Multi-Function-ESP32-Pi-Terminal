#pragma once

#include <QJsonObject>

// 桥板 UID 索引密钥的下发/清除命令构造。
//
// 密钥来自宿主 uid_index.key，只在 PBR1 认证握手完成后经加密控制通道发往
// 桥板；桥板只存 RAM。这里只负责构造命令，不发送、不记录密钥内容。
// `buildDeliveryCommand()` 在密钥缺失/损坏时失败（返回 false），调用方不得
// 用占位密钥继续 —— 桥板保持 key_ready=false，不产生刷卡事件。
namespace RfidKey {

bool buildDeliveryCommand(QJsonObject *command);
QJsonObject clearCommand();

}  // namespace RfidKey
