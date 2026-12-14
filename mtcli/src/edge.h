#pragma once

#include <QString>

namespace mtcli {

struct EdgeOptions {
    QString endpoint;   // https://host:8444，空则读配置文件
    QString deviceId;   // 证书 CN
    QString caPath;     // 边 CA
    bool force = false; // 已有证书也重新配对
};

// 自动配对：取码 → CSR → redeem → 落证书。成功返回 0。
int edgeAutopair(const EdgeOptions &options);
// 显示 endpoint/证书/到期/设备 ID。
int edgeStatus();
// 续期（剩余 <30 天或 --force）。
int edgeRenew(const EdgeOptions &options);

}  // namespace mtcli
