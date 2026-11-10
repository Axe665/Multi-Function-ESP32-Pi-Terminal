#pragma once

#include "hypervisor/FeatureStore.h"

#include <QString>

namespace hypervisor {

// server-side 匿名聚合：只写 L2 聚合到 outbox，不写 userId/原始序列。
// 本轮不联网；outbox 是后续边侧拉取/推送的交接点。
class ServerSideAggregator {
public:
    ServerSideAggregator() = default;

    void setOutbox(const QString &path, const QString &deviceId, const QString &edgeId);
    bool enabled() const { return !path_.isEmpty(); }
    QString outboxPath() const { return path_; }

    // 每次最多写一条 telemetry.v1；k<5 或没有数据时返回 0。
    // force=true 供测试/手动刷新使用；默认按 5min 节流。
    int flush(const FeatureStore &store, qint64 nowMs, bool force = false, QString *error = nullptr);

    static constexpr int kAnonymity = 5;
    static constexpr qint64 kMinIntervalMs = 5LL * 60 * 1000;

private:
    QString path_;
    QString deviceId_ = QStringLiteral("orpi-terminal");
    QString edgeId_ = QStringLiteral("local-edge");
    qint64 lastFlushMs_ = 0;
};

}  // namespace hypervisor
