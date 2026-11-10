#pragma once

#include "hypervisor/HypervisorIdentity.h"
#include "hypervisor/FeatureStore.h"
#include "hypervisor/RuleEngine.h"
#include "hypervisor/ServerSideAggregator.h"

#include <QJsonObject>
#include <QString>

namespace hypervisor {

class HypervisorEngine {
public:
    struct Session {
        bool bound = false;
        QString userKey;
        QString locale = QStringLiteral("zh");
    };

    HypervisorEngine();

    bool loadRulesFile(const QString &path, QString *error = nullptr);
    bool loadRulesJson(const QJsonObject &root, QString *error = nullptr);
    bool loadDefaultRules(QString *error = nullptr);
    // 设备假名身份（方案 §4.2）：stateDir 为空时用默认目录。
    bool configureIdentity(const QString &stateDir, QString *error = nullptr);
    bool identityReady() const { return identity_.valid(); }
    QString identitySaltPath() const { return identity_.saltPath(); }
    void setServerSideOutbox(const QString &path, const QString &deviceId = {},
                             const QString &edgeId = {});
    int ruleCount() const { return rules_.ruleCount(); }

    QJsonObject handle(const QJsonObject &request, Session *session, qint64 nowMs);

private:
    QJsonObject hello(const QJsonObject &params, Session *session);
    QJsonObject record(const QJsonObject &params, Session *session, qint64 nowMs);
    QJsonObject advise(const QJsonObject &params, Session *session, qint64 nowMs);
    QJsonObject health(qint64 nowMs) const;
    QJsonObject reportNow(qint64 nowMs);
    QJsonObject adviceFor(const QString &requestId, int moduleId, const QVector<AdviceItem> &items,
                          qint64 nowMs) const;

    FeatureStore store_;
    RuleEngine rules_;
    ServerSideAggregator serverSide_;
    DeviceIdentity identity_;
    qint64 startedAtMs_ = 0;
};

}  // namespace hypervisor
