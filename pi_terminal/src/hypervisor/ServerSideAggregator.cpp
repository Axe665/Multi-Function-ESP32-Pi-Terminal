#include "hypervisor/ServerSideAggregator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>

#include <algorithm>

namespace hypervisor {

namespace {
struct Group {
    QString metric;
    int moduleId = 0;
    QSet<QString> subjects;
    int samples = 0;
    double meanSum = 0.0;
    double slopeSum = 0.0;
    double zSum = 0.0;
};
}  // namespace

void ServerSideAggregator::setOutbox(const QString &path, const QString &deviceId,
                                     const QString &edgeId)
{
    path_ = path;
    deviceId_ = deviceId.isEmpty() ? QStringLiteral("orpi-terminal") : deviceId;
    edgeId_ = edgeId.isEmpty() ? QStringLiteral("local-edge") : edgeId;
    lastFlushMs_ = 0;
}

int ServerSideAggregator::flush(const FeatureStore &store, qint64 nowMs, bool force, QString *error)
{
    if (error) error->clear();
    if (path_.isEmpty()) return 0;
    if (!force && lastFlushMs_ > 0 && nowMs - lastFlushMs_ < kMinIntervalMs) return 0;

    QMap<QString, Group> groups;
    for (const FeatureSnapshot &snapshot : store.allSnapshots(nowMs)) {
        for (const MetricFeature &metric : snapshot.metrics) {
            const WindowFeature feature = metric.windows.value(QStringLiteral("5m"));
            if (feature.n <= 0) continue;
            const QString key = QString::number(metric.moduleId) + QLatin1Char('|') + metric.metric;
            Group &group = groups[key];
            group.metric = metric.metric;
            group.moduleId = metric.moduleId;
            group.subjects.insert(snapshot.userKey);
            group.samples += feature.n;
            group.meanSum += feature.mean;
            group.slopeSum += feature.slope;
            group.zSum += feature.z;
        }
    }

    QJsonArray aggregates;
    for (const Group &group : groups) {
        if (group.subjects.size() < kAnonymity) continue;
        if (group.samples < kAnonymity) continue;
        const int subjects = group.subjects.size();
        aggregates.append(QJsonObject{
            {QStringLiteral("metric"), group.metric},
            {QStringLiteral("module_id"), group.moduleId},
            {QStringLiteral("n_subjects"), subjects},
            {QStringLiteral("n_samples"), group.samples},
            {QStringLiteral("mean"), group.meanSum / subjects},
            {QStringLiteral("slope"), group.slopeSum / subjects},
            {QStringLiteral("z"), group.zSum / subjects},
            {QStringLiteral("k"), kAnonymity},
        });
    }
    if (aggregates.isEmpty()) return 0;

    QDir().mkpath(QFileInfo(path_).absolutePath());
    QFile file(path_);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        if (error) *error = file.errorString();
        return 0;
    }
    QFile::setPermissions(path_, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const QJsonObject batch{
        {QStringLiteral("schema"), QStringLiteral("orpi.telemetry.v1")},
        {QStringLiteral("device_id"), deviceId_},
        {QStringLiteral("edge_id"), edgeId_},
        {QStringLiteral("sent_at"), static_cast<double>(nowMs)},
        {QStringLiteral("window"), QJsonObject{{QStringLiteral("from"), static_cast<double>(nowMs - kMinIntervalMs)},
                                                {QStringLiteral("to"), static_cast<double>(nowMs)},
                                                {QStringLiteral("step_ms"), 300000}}},
        {QStringLiteral("aggregates"), aggregates},
        {QStringLiteral("privacy"), QJsonObject{{QStringLiteral("k"), kAnonymity},
                                                 {QStringLiteral("pseudonym"), QStringLiteral("hmac16")},
                                                 {QStringLiteral("raw"), false}}},
    };
    file.write(QJsonDocument(batch).toJson(QJsonDocument::Compact));
    file.write("\n");
    file.close();
    lastFlushMs_ = nowMs;
    return aggregates.size();
}

}  // namespace hypervisor
