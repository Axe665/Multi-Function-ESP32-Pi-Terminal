#include "core/ModuleAdviceApi.h"

#include "core/HypervisorClient.h"

#include <QUuid>

ModuleAdviceApi::ModuleAdviceApi(HypervisorClient *client, QObject *parent)
    : QObject(parent), client_(client)
{
    if (client_) {
        connect(client_, &HypervisorClient::adviceCompleted, this,
                &ModuleAdviceApi::onAdviceCompleted);
        connect(client_, &HypervisorClient::adviceHistoryChanged, this, [this] {
            QVariantList filtered;
            for (const QVariant &row : client_->adviceHistory()) {
                const QVariantMap item = row.toMap();
                if (moduleId_ > 0 && item.value(QStringLiteral("module_id")).toInt() != moduleId_)
                    continue;
                filtered.append(item);
            }
            history_ = filtered;
            emit historyChanged();
        });
        connect(client_, &HypervisorClient::stateChanged, this, [this] {
            const bool ready = sessionReady_ && moduleId_ > 0 && client_ && client_->connected();
            if (ready_ != ready) {
                ready_ = ready;
                if (!ready_ && status_ == QLatin1String("ready")) status_ = QStringLiteral("unavailable");
                emit stateChanged();
            }
        });
    }
}

void ModuleAdviceApi::setModuleId(int moduleId)
{
    if (moduleId_ == moduleId) return;
    moduleId_ = moduleId;
    ready_ = sessionReady_ && moduleId_ > 0 && client_ && client_->connected();
    emit stateChanged();
}

void ModuleAdviceApi::setSessionReady(bool ready)
{
    if (sessionReady_ == ready) return;
    sessionReady_ = ready;
    const bool nowReady = sessionReady_ && moduleId_ > 0 && client_ && client_->connected();
    if (ready_ != nowReady) {
        ready_ = nowReady;
        emit stateChanged();
    }
}

void ModuleAdviceApi::request(const QVariantMap &options)
{
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    pendingRequestId_ = requestId;
    pendingRecord_ = options.value(QStringLiteral("record")).toString().trimmed();

    if (!client_ || moduleId_ <= 0 || !sessionReady_) {
        setState(QStringLiteral("unavailable"), QStringLiteral("UNAVAILABLE"));
        emit adviceFailed(requestId, QStringLiteral("UNAVAILABLE"));
        return;
    }
    if (!client_->connected()) {
        setState(QStringLiteral("unavailable"), QStringLiteral("UNAVAILABLE"));
        emit adviceFailed(requestId, QStringLiteral("UNAVAILABLE"));
        return;
    }

    pending_ = true;
    setState(QStringLiteral("refreshing"));
    // 复用宿主既有的“拉 7 天记录 → record → advise”链路；授权与用户绑定都在宿主侧。
    // record 必须带进请求（方案 §4.5）：否则只能靠「库里第一条记录」猜。
    const int windowMs = options.value(QStringLiteral("windowMs"), 300000).toInt();
    if (!client_->refresh(moduleId_, windowMs, pendingRecord_)) {
        // 未受理（未连接/忙/库未开）：必须结束自己的 loading 状态并回报失败，
        // 否则模块页永远停在 refreshing。原来 refresh 是 void，三条早退分支
        // 都不回调，pending_ 永远为 true。
        const QString code = client_->lastRefreshError().isEmpty()
                                 ? QStringLiteral("UNAVAILABLE")
                                 : client_->lastRefreshError();
        pending_ = false;
        setState(QStringLiteral("unavailable"), code);
        emit adviceFailed(pendingRequestId_, code);
        pendingRequestId_.clear();
        pendingRecord_.clear();
    }
}

void ModuleAdviceApi::loadHistory()
{
    if (!client_ || moduleId_ <= 0 || !sessionReady_) return;
    client_->requestAdviceHistory();
}

void ModuleAdviceApi::clear()
{
    pending_ = false;
    pendingRequestId_.clear();
    pendingRecord_.clear();
    setState(QStringLiteral("unavailable"));
}

QVariantMap ModuleAdviceApi::advicePayload(const QVariantList &items, const QString &source)
{
    return QVariantMap{{QStringLiteral("items"), items},
                       {QStringLiteral("source"), source.isEmpty()
                                                       ? QStringLiteral("local") : source}};
}

void ModuleAdviceApi::onAdviceCompleted(int moduleId, const QVariantList &items,
                                        const QString &source, const QString &errorCode)
{
    if (!pending_ || moduleId != moduleId_) return;
    pending_ = false;
    const QString requestId = pendingRequestId_;
    pendingRequestId_.clear();

    if (!errorCode.isEmpty() && errorCode != QLatin1String("NO_ADVICE")) {
        setState(QStringLiteral("error"), errorCode);
        emit adviceFailed(requestId, errorCode);
        return;
    }
    if (errorCode == QLatin1String("NO_ADVICE")) {
        setState(QStringLiteral("no_advice"));
        emit adviceReady(requestId, advicePayload({}, source));
        return;
    }

    QVariantList filtered;
    const QString prefix = pendingRecord_.isEmpty() ? QString() : pendingRecord_ + QLatin1Char('.');
    for (const QVariant &value : items) {
        const QVariantMap row = value.toMap();
        if (prefix.isEmpty() || row.value(QStringLiteral("metric")).toString().startsWith(prefix))
            filtered.append(row);
    }
    pendingRecord_.clear();
    setState(QStringLiteral("ready"));
    emit adviceReady(requestId, advicePayload(filtered, source));
}

void ModuleAdviceApi::setState(const QString &status, const QString &error)
{
    status_ = status;
    lastError_ = error;
    emit stateChanged();
}
