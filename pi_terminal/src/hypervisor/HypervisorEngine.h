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
        // 方案 §4.1：hello 带 session/uid/exp/sig；signedHello 表示签名已验过。
        bool signedHello = false;
        QString userKey;
        QString sessionId;
        QString userId;  // 只在会话内保留，不落盘、不回显
        qint64 expiresAtMs = 0;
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
    // 系统级部署可在单元里打开：没有 sig 的 hello 一律拒绝（方案 §4.1）。
    void setRequireHelloSignature(bool required) { requireHelloSignature_ = required; }
    bool requireHelloSignature() const { return requireHelloSignature_; }
    int ruleCount() const { return rules_.ruleCount(); }

    QJsonObject handle(const QJsonObject &request, Session *session, qint64 nowMs);

private:
    QJsonObject hello(const QJsonObject &params, Session *session, qint64 nowMs);
    QJsonObject record(const QJsonObject &params, Session *session, qint64 nowMs);
    QJsonObject advise(const QJsonObject &params, Session *session, qint64 nowMs);
    QJsonObject health(qint64 nowMs) const;
    QJsonObject reportNow(const QString &reason, qint64 nowMs);
    static QJsonObject withAck(QJsonObject result);
    QJsonObject adviceFor(const QString &requestId, int moduleId, const QVector<AdviceItem> &items,
                          qint64 nowMs) const;

    FeatureStore store_;
    RuleEngine rules_;
    ServerSideAggregator serverSide_;
    DeviceIdentity identity_;
    qint64 startedAtMs_ = 0;
    bool requireHelloSignature_ = false;
};

}  // namespace hypervisor
