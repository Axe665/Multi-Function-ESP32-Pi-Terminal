#include "core/ModuleAdviceApi.h"

#include "core/HypervisorClient.h"

#include <QSettings>
#include <QUuid>

ModuleAdviceApi::ModuleAdviceApi(HypervisorClient *client, QObject *parent)
    : QObject(parent), client_(client)
{
    // 30 s 兜底：daemon 侧本地文案模型在 Pi 上要 15–45 s，给到 45 s，
    // 再多就是真出问题了——页面必须离开「生成中…」。
    requestTimeout_.setSingleShot(true);
    requestTimeout_.setInterval(45000);
    connect(&requestTimeout_, &QTimer::timeout, this, [this] {
        if (!pending_) return;
        finishPending(pendingRequestId_, QStringLiteral("TIMEOUT"));
    });
    if (client_) {
        connect(client_, &HypervisorClient::adviceCompleted, this,
                &ModuleAdviceApi::onAdviceCompleted);
        connect(client_, &HypervisorClient::adviceHistoryChanged, this,
                [this] { refreshHistoryFromClient(); });
        connect(client_, &HypervisorClient::stateChanged, this, [this] {
            const bool ready = sessionReady_ && moduleId_ > 0 && client_
                               && client_->connected() && accessAllowed();
            if (ready_ != ready) {
                ready_ = ready;
                if (!ready_ && status_ == QLatin1String("ready")) status_ = QStringLiteral("unavailable");
                emit stateChanged();
                // 页面可能先于 Hypervisor 连接打开；连接就绪后才补拉历史。
                // 以前的页面只有手动点「生成建议」或恰好发生其它刷新时才看得到历史。
                if (ready_) loadHistory();
            }
        });
        // 云端结果可能晚于本地结果到达：HypervisorClient 在“本地已发过 adviceCompleted”
        // 时不会再发第二个完成事件，模块页若只靠 adviceCompleted 永远只显示本地文案。
        // 这里监听 adviceChanged，当来源翻成 api 且模块匹配时，把云端条目更新到页面。
        connect(client_, &HypervisorClient::adviceChanged, this, [this] {
            if (!sessionReady_ || moduleId_ <= 0 || !client_) return;
            if (client_->adviceSource() != QLatin1String("api")) return;
            if (client_->lastModuleId() != moduleId_) return;
            const QVariantList items = client_->advice();
            if (items.isEmpty()) return;
            pending_ = false;
            requestTimeout_.stop();
            pendingRequestId_.clear();
            pendingRecord_.clear();
            setState(QStringLiteral("ready"));
            qInfo().noquote() << "advice page: cloud update module=" << moduleId_
                              << "items=" << items.size();
            emit adviceReady(QString(), advicePayload(items, QStringLiteral("api")));
        });
    }
}

void ModuleAdviceApi::setModuleId(int moduleId)
{
    if (moduleId_ == moduleId) return;
    moduleId_ = moduleId;
    ready_ = sessionReady_ && moduleId_ > 0 && client_ && client_->connected()
             && accessAllowed();
    refreshHistoryFromClient();
    emit stateChanged();
    // 打开模块页时立刻取一次本模块历史，不再依赖用户先点「生成建议」。
    if (ready_) loadHistory();
}

void ModuleAdviceApi::setSessionReady(bool ready)
{
    if (sessionReady_ == ready) return;
    sessionReady_ = ready;
    refreshAccessState();
}

void ModuleAdviceApi::setSessionManager(security::SessionManager *session)
{
    if (gate_.sessionManager() == session) return;
    if (security::SessionManager *previous = gate_.sessionManager())
        disconnect(previous, nullptr, this, nullptr);
    gate_.setSessionManager(session);
    if (session) {
        connect(session, &security::SessionManager::changed, this,
                &ModuleAdviceApi::refreshAccessState, Qt::UniqueConnection);
        connect(session, &security::SessionManager::lockStateChanged, this,
                &ModuleAdviceApi::refreshAccessState, Qt::UniqueConnection);
    }
    refreshAccessState();
}

void ModuleAdviceApi::setDeviceBinding(security::DeviceBindingManager *binding)
{
    if (gate_.deviceBinding() == binding) return;
    if (security::DeviceBindingManager *previous = gate_.deviceBinding())
        disconnect(previous, nullptr, this, nullptr);
    gate_.setDeviceBinding(binding);
    if (binding) {
        connect(binding, &security::DeviceBindingManager::pendingChanged, this,
                &ModuleAdviceApi::refreshAccessState, Qt::UniqueConnection);
    }
    refreshAccessState();
}

void ModuleAdviceApi::setDeviceUid(const QString &deviceUid)
{
    if (deviceUid_ == deviceUid) return;
    deviceUid_ = deviceUid;
    refreshAccessState();
}

void ModuleAdviceApi::setModuleInstance(const QString &instance)
{
    if (moduleInstance_ == instance) return;
    moduleInstance_ = instance;
    refreshAccessState();
}

security::ModuleUseGate::Decision ModuleAdviceApi::accessDecision(
    security::ModuleUseGate::Purpose purpose) const
{
    return gate_.check(deviceUid_, moduleId_, moduleInstance_, purpose);
}

bool ModuleAdviceApi::accessAllowed() const
{
    return accessDecision(security::ModuleUseGate::Purpose::Foreground).allowed();
}

void ModuleAdviceApi::refreshAccessState()
{
    if (!accessAllowed()) {
        // 撤权/锁屏/切用户后立即结束在途建议请求并清掉内存里的历史，页面不再
        // 继续显示旧授权下拉到的内容（库里历史数据本身保留）。
        if (pending_) {
            const QString requestId = pendingRequestId_;
            pending_ = false;
            requestTimeout_.stop();
            pendingRequestId_.clear();
            pendingRecord_.clear();
            const auto decision = accessDecision(security::ModuleUseGate::Purpose::Foreground);
            setState(QStringLiteral("unavailable"), decision.errorCode);
            emit adviceFailed(requestId, decision.errorCode);
        }
        if (!history_.isEmpty()) {
            history_.clear();
            emit historyChanged();
        }
    }
    const bool nowReady = sessionReady_ && moduleId_ > 0 && client_ && client_->connected()
                          && accessAllowed();
    if (ready_ != nowReady) {
        ready_ = nowReady;
        if (!ready_ && status_ == QLatin1String("ready")) status_ = QStringLiteral("unavailable");
        emit stateChanged();
        if (ready_) loadHistory();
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
    // 访问门控（§4）：未登录/访客/锁屏/待改 PIN/未审批/待审批/已撤销/无主
    // 一律不发建议，错误码稳定返回给页面。
    const security::ModuleUseGate::Decision decision =
        accessDecision(security::ModuleUseGate::Purpose::Foreground);
    if (!decision.allowed()) {
        setState(QStringLiteral("unavailable"), decision.errorCode);
        emit adviceFailed(requestId, decision.errorCode);
        return;
    }

    pending_ = true;
    // v2.3：页面兜底与设置页「推理超时」对齐。内部清理用「预算 + 5 秒」，
    // 页面还要覆盖「重放历史记录 + 规则 + 文案」整条链，所以取 45 秒与
    // 「预算 + 15 秒」中较大者（30 秒档 → 45 秒；120 秒档 → 135 秒）。
    QSettings adviceSettings;
    const int budgetMs = qBound(15000,
        adviceSettings.value(QStringLiteral("advice/timeoutMs"), 30000).toInt(), 120000);
    requestTimeout_.setInterval(qBound(45000, budgetMs + 15000, 135000));
    requestTimeout_.start();
    qInfo().noquote() << "advice page: request module=" << moduleId_
                      << "record=" << pendingRecord_ << "window="
                      << options.value(QStringLiteral("windowMs")).toInt();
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

void ModuleAdviceApi::refreshHistoryFromClient()
{
    QVariantList filtered;
    if (client_ && accessAllowed()) {
        for (const QVariant &row : client_->adviceHistory()) {
            const QVariantMap item = row.toMap();
            if (moduleId_ > 0 && item.value(QStringLiteral("module_id")).toInt() != moduleId_)
                continue;
            filtered.append(item);
        }
    }
    history_ = filtered;
    emit historyChanged();
}

void ModuleAdviceApi::loadHistory()
{
    if (!client_ || moduleId_ <= 0 || !sessionReady_) return;
    // 门控不通过不向 daemon 拉历史（即使页面曾处于已授权状态）。
    if (!accessAllowed()) return;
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
    // 本对象已经按模块绑定了 moduleId，回调里的 moduleId 只是辅助校验：
    // daemon 在部分路径（本地规则建议）不回填 module_id，回 0。旧实现要求
    // 严格相等，结果「日志里 items=1、页面上永远生成中…」。只有明确给了
    // 别的模块号才丢弃。
    qInfo().noquote() << "advice page: completion module=" << moduleId
                      << "bound=" << moduleId_ << "pending=" << pending_
                      << "items=" << items.size() << "error=" << errorCode;
    if (!pending_) return;
    requestTimeout_.stop();
    if (moduleId > 0 && moduleId != moduleId_) {
        qWarning().noquote() << "advice: completion for module" << moduleId
                             << "ignored by page bound to" << moduleId_;
        return;
    }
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

    // 按 record 过滤只是为了在「一个模块有多条记录」时把别的记录的建议摘掉。
    // 但 metric 的命名权在 daemon 侧：可能是 `<record>.<field>`，也可能就是
    // 字段名，或者整条 record 名。只认 `<record>.` 前缀会让页面永远收到 0 条
    // （daemon 明明产出了建议，日志里 items=1，页面却显示「暂无建议」）。
    // 所以：先按 `<record>` / `<record>.` 收窄；收窄后为空就退回全集——
    // 上游已经按 module_id 过滤过，不会串到别的模块。
    QVariantList filtered;
    const QString record = pendingRecord_;
    if (!record.isEmpty()) {
        for (const QVariant &value : items) {
            const QVariantMap row = value.toMap();
            const QString metric = row.value(QStringLiteral("metric")).toString();
            if (metric == record || metric.startsWith(record + QLatin1Char('.')))
                filtered.append(row);
        }
        if (filtered.isEmpty()) {
            QStringList seen;
            for (const QVariant &value : items) {
                const QString metric = value.toMap().value(QStringLiteral("metric")).toString();
                if (!metric.isEmpty() && !seen.contains(metric)) seen.append(metric);
            }
            qInfo().noquote() << "advice: record filter '" << record
                              << "' matched nothing; keeping all" << items.size()
                              << "item(s), metrics=" << seen.join(QLatin1Char(','));
            filtered = items;
        }
    } else {
        filtered = items;
    }
    pendingRecord_.clear();
    setState(QStringLiteral("ready"));
    emit adviceReady(requestId, advicePayload(filtered, source));
}

void ModuleAdviceApi::finishPending(const QString &requestId, const QString &errorCode)
{
    requestTimeout_.stop();
    pending_ = false;
    pendingRequestId_.clear();
    pendingRecord_.clear();
    if (!errorCode.isEmpty()) {
        setState(QStringLiteral("error"), errorCode);
        emit adviceFailed(requestId, errorCode);
        return;
    }
    setState(QStringLiteral("ready"));
}

void ModuleAdviceApi::setState(const QString &status, const QString &error)
{
    status_ = status;
    lastError_ = error;
    emit stateChanged();
}
