#include "net/NetworkPolicyController.h"
#include "i18n/Translations.h"

#include "core/NetworkGate.h"
#include "security/SessionManager.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>

namespace {
QString defaultPath() {
    const QString override = qEnvironmentVariable("ORANGE_PI_NETWORK_POLICY");
    if (!override.isEmpty()) return override;
    return QStringLiteral("/etc/orange-pi-terminal/network-policy.json");
}

QString defaultHelper() {
    const QString override = qEnvironmentVariable("ORANGE_PI_NET_POLICY_HELPER");
    if (!override.isEmpty()) return override;
    // 安装树统一 /opt/orange-pi-terminal：bin/ 相对 ../libexec/orange-pi-terminal。
    // 相对路径优先，避免构建前缀与安装前缀不一致时 pkexec/polkit 找不到 helper。
    const QString relative = QCoreApplication::applicationDirPath()
        + QStringLiteral("/../libexec/orange-pi-terminal/net-policy-helper");
    const QFileInfo relativeInfo(relative);
    if (relativeInfo.isExecutable()) {
        // pkexec 的 polkit 规则按 exec.path 精确匹配；必须交出规范化后的
        // 绝对路径，否则 /opt/.../bin/../libexec/... 不匹配规则，会退回
        // auth_admin 弹 root 密码框，联网权限保存表现为“点了没生效”。
        const QString canonical = relativeInfo.canonicalFilePath();
        return canonical.isEmpty() ? relativeInfo.absoluteFilePath() : canonical;
    }
#ifdef PI_NET_POLICY_HELPER
    if (QFileInfo(QStringLiteral(PI_NET_POLICY_HELPER)).isExecutable())
        return QStringLiteral(PI_NET_POLICY_HELPER);
#endif
    return QStringLiteral("/opt/orange-pi-terminal/libexec/orange-pi-terminal/net-policy-helper");
}

QVariantMap appToMap(const NetworkPolicy::AppPolicy &app) {
    QVariantMap map;
    map.insert(QStringLiteral("id"), app.id);
    map.insert(QStringLiteral("name"), NetworkPolicy::displayName(app.id));
    map.insert(QStringLiteral("enabled"), app.enabled);
    return map;
}
}  // namespace

NetworkPolicyController::NetworkPolicyController(QString path, QObject *parent)
    : QObject(parent), path_(path.isEmpty() ? defaultPath() : std::move(path)),
      helperPath_(defaultHelper()), policy_(NetworkPolicy::defaults())
{
    refresh();
}

void NetworkPolicyController::setSessionManager(security::SessionManager *session) {
    if (session_ == session) return;
    if (session_) disconnect(session_, nullptr, this, nullptr);
    session_ = session;
    // 异步重验的结果统一从这里回来：saveAsync 只负责发起，不在调用栈上等。
    if (session_) {
        connect(session_, &security::SessionManager::adminReauthFinished, this,
                &NetworkPolicyController::onAdminReauth);
    }
}

void NetworkPolicyController::setGate(NetworkGate *gate) {
    gate_ = gate;
    applyToGate();
}

bool NetworkPolicyController::helperInstalled() const {
    return QFileInfo(helperPath_).isExecutable();
}

QVariantList NetworkPolicyController::apps() const {
    QVariantList out;
    for (const NetworkPolicy::AppPolicy &app : policy_.apps) out.append(appToMap(app));
    return out;
}

QVariantList NetworkPolicyController::modules() const {
    QVariantList out;
    for (const NetworkPolicy::ModulePolicy &module : policy_.modules) {
        out.append(QVariantMap{{QStringLiteral("id"), module.id},
                               {QStringLiteral("network"), module.network},
                               {QStringLiteral("file"), module.file}});
    }
    return out;
}

bool NetworkPolicyController::moduleNetworkEnabled(const QString &id) const {
    for (const NetworkPolicy::ModulePolicy &module : policy_.modules)
        if (module.id == id) return module.network;
    return false;
}

bool NetworkPolicyController::moduleFileEnabled(const QString &id) const {
    for (const NetworkPolicy::ModulePolicy &module : policy_.modules)
        if (module.id == id) return module.file;
    return false;
}

void NetworkPolicyController::setError(const QString &error) {
    if (lastError_ == error) return;
    lastError_ = error;
    emit changed();
}

void NetworkPolicyController::refresh() {
    QString error;
    policy_ = NetworkPolicy::loadFile(path_, &error);
    loaded_ = error.isEmpty();
    if (!loaded_) {
        // 分两种情况：文件**不存在**（首次运行）用 initialPolicy 给一个可用起点
        // （advice 默认放行）；文件**存在但损坏/不可读**必须 fail-closed 全拒，
        // 不能因为解析失败就退回宽松默认。
        if (QFileInfo::exists(path_)) {
            policy_ = NetworkPolicy::defaults();
            lastError_ = error;
        } else {
            policy_ = NetworkPolicy::initialPolicy();
            lastError_.clear();
        }
    } else {
        lastError_.clear();
    }
    applyToGate();
    emit changed();
}

void NetworkPolicyController::applyToGate() {
    if (!gate_) return;
    // 总闸是运行期紧急开关，策略刷新不能把它重新打开。
    for (const NetworkPolicy::AppPolicy &app : policy_.apps) {
        gate_->setFeatureEnabledFromUi(NetworkPolicy::purposeForApp(app.id), app.enabled);
    }
    emit policyApplied();
}

QVariantMap NetworkPolicyController::save(const QVariantList &apps,
                                          const QVariantList &modules,
                                          const QString &pin) {
    // 【已废弃】同步签名保留只为旧调用点不编译失败。真正保存走 saveAsync，
    // 结果经 saveFinished 回传；这里立即返回失败，调用方读到 false 属于预期。
    // 语义陷阱（已知并记录）：若旧调用点仍在用，可能出现「实际已保存、界面报失败」。
    // 现存旧调用点：qml/NetworkPermissionsPage.qml（旧栈，宿主正在删除）与
    // tests/network_policy_controller_test.cpp（不可改，需要后续迁移到信号断言）。
    saveAsync(apps, modules, pin);
    return QVariantMap{{QStringLiteral("ok"), false},
                       {QStringLiteral("code"), QStringLiteral("ASYNC_ONLY")},
                       {QStringLiteral("error"),
                        i18n::t(QStringLiteral("保存已改为异步：请改用 saveAsync 并等待 saveFinished"))}};
}

void NetworkPolicyController::saveAsync(const QVariantList &apps,
                                        const QVariantList &modules,
                                        const QString &pin) {
    if (saving_) {
        emit saveFinished(false, i18n::t(QStringLiteral("保存正在进行中")));
        return;
    }
    if (!session_ || !session_->loggedIn() || !session_->isAdmin()) {
        emit saveFinished(false, i18n::t(QStringLiteral("需要管理员会话")));
        return;
    }
    saving_ = true;
    pendingApps_ = apps;
    pendingModules_ = modules;
    // 第一段：管理员 PIN 重验。PBKDF2 在 KdfClient 子进程里算，主线程不阻塞；
    // SessionManager 保证 adminReauthFinished 恰好回传一次（含同步回退路径）。
    session_->verifyAdminPinForPolicyAsync(pin);
}

void NetworkPolicyController::onAdminReauth(bool ok, const QString &code) {
    // 不是本次保存发起的重验（例：别的页面直接调了重验）——不接管结果。
    if (!saving_) return;
    if (!ok) {
        finishSave(false, reauthMessage(code));
        return;
    }

    QJsonObject appObject;
    for (const QString &id : NetworkPolicy::appIds()) {
        for (const QVariant &value : pendingApps_) {
            const QVariantMap entry = value.toMap();
            if (entry.value(QStringLiteral("id")).toString() != id) continue;
            QJsonObject json{{QStringLiteral("enabled"), entry.value(QStringLiteral("enabled")).toBool()}};
            appObject.insert(id, json);
            break;
        }
    }
    const QJsonObject root{{QStringLiteral("schema"), QLatin1String(NetworkPolicy::Schema)},
                           {QStringLiteral("version"), NetworkPolicy::Version},
                           {QStringLiteral("apps"), appObject},
                           {QStringLiteral("modules"), [this] {
                                QJsonObject out;
                                for (const QVariant &value : pendingModules_) {
                                    const QVariantMap entry = value.toMap();
                                    const QString id = entry.value(QStringLiteral("id")).toString();
                                    if (id.isEmpty()) continue;
                                    out.insert(id, QJsonObject{
                                        {QStringLiteral("network"), entry.value(QStringLiteral("network")).toBool()},
                                        {QStringLiteral("file"), entry.value(QStringLiteral("file")).toBool()}});
                                }
                                return out;
                            }()}};
    NetworkPolicy::Policy parsed;
    QString error;
    if (!NetworkPolicy::parse(root, &parsed, &error)) {
        finishSave(false, error);
        return;
    }
    beginHelperWrite(root);
}

QString NetworkPolicyController::reauthMessage(const QString &code) {
    if (code == QLatin1String("AUTH_FAILED")) return i18n::t(QStringLiteral("管理员 PIN 验证失败"));
    if (code == QLatin1String("RATE_LIMITED")) return i18n::t(QStringLiteral("尝试次数过多，请稍后再试"));
    if (code == QLatin1String("NOT_AUTHORIZED")) return i18n::t(QStringLiteral("需要管理员会话"));
    if (code == QLatin1String("BUSY")) return i18n::t(QStringLiteral("正在验证，请稍候"));
    if (code == QLatin1String("STALE")) return i18n::t(QStringLiteral("会话已变化，请重试"));
    return code.isEmpty() ? i18n::t(QStringLiteral("管理员 PIN 验证失败")) : code;
}

void NetworkPolicyController::beginHelperWrite(const QJsonObject &root) {
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Compact);
    const QFileInfo helper(helperPath_);
    if (!helper.isExecutable()) {
        // 安全模型不做降级：没有 helper 就拒绝保存（fail-closed）。
        // 开发/部署都必须先把 helper 装到 helperPath_；部署步骤见 docs/DEPLOY.md。
        finishSave(false,
                   i18n::t(QStringLiteral("策略 helper 不存在或不可执行：%1（请先安装 net-policy-helper）"))
                       .arg(helperPath_));
        return;
    }

    QString program;
    QStringList arguments;
    // 测试/开发：显式 helper 环境变量时直接调用，并用 --policy 指向临时文件。
    // 生产：pkexec 以 root 调 helper，helper 只写固定系统路径。
    if (!qEnvironmentVariable("ORANGE_PI_NET_POLICY_HELPER").isEmpty()) {
        program = helperPath_;
        arguments << QStringLiteral("--policy") << path_;
    } else {
        program = QStringLiteral("pkexec");
        arguments << helperPath_;
    }

    cleanupHelper();
    helperTimedOut_ = false;
    helper_ = new QProcess(this);
    helper_->setProcessChannelMode(QProcess::SeparateChannels);

    connect(helper_, &QProcess::started, this, [this, payload] {
        if (!helper_) return;
        helper_->write(payload);
        helper_->closeWriteChannel();
    });
    connect(helper_, &QProcess::finished, this,
            [this](int exitCode, QProcess::ExitStatus status) {
        if (!helper_) return;
        const bool timedOut = helperTimedOut_;
        const QString stderrText =
            QString::fromLocal8Bit(helper_->readAllStandardError()).trimmed();
        cleanupHelper();
        if (timedOut) {
            finishSave(false, i18n::t(QStringLiteral("策略 helper 超时")));
            return;
        }
        if (status != QProcess::NormalExit || exitCode != 0) {
            finishSave(false, stderrText.isEmpty()
                                  ? i18n::t(QStringLiteral("策略 helper 失败（退出码 %1）")).arg(exitCode)
                                  : stderrText);
            return;
        }
        // 写盘成功后重新读回：策略文件是唯一真值，helper 写完也可能被外部改过。
        refresh();
        if (!loaded_) {
            finishSave(false, lastError_);
            return;
        }
        finishSave(true, QString());
    });
    connect(helper_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!helper_ || error != QProcess::FailedToStart) return;
        const QString detail = helper_->errorString();
        cleanupHelper();
        finishSave(false, i18n::t(QStringLiteral("无法启动策略 helper（pkexec 缺失？）：%1")).arg(detail));
    });

    // 8 s 总预算，与旧 waitForFinished(8000) 的上限一致：超时后 kill 并收尾，
    // 绝不让保存永久挂着。kill 之后 finished 通常立刻到；1 s 兜底防止它不来。
    helperTimeout_ = new QTimer(this);
    helperTimeout_->setSingleShot(true);
    helperTimeout_->setInterval(8000);
    connect(helperTimeout_, &QTimer::timeout, this, [this] {
        if (!helper_) return;
        helperTimedOut_ = true;
        helper_->kill();
        QTimer::singleShot(1000, this, [this] {
            if (!helper_) return;
            finishSave(false, i18n::t(QStringLiteral("策略 helper 超时")));
        });
    });
    helperTimeout_->start();
    helper_->start(program, arguments);
}

void NetworkPolicyController::cleanupHelper() {
    if (helperTimeout_) {
        helperTimeout_->stop();
        helperTimeout_->deleteLater();
        helperTimeout_ = nullptr;
    }
    if (helper_) {
        QProcess *process = helper_;
        helper_ = nullptr;
        // 在可能由该进程自己的信号触发的回调里，只能 deleteLater；
        // 先断开本对象的连接，避免指针置空后还有回调进来。
        process->disconnect(this);
        process->deleteLater();
    }
}

void NetworkPolicyController::finishSave(bool ok, const QString &message) {
    // 超时兜底与 finished 回调可能争着收尾：只认第一次。
    if (!saving_) return;
    saving_ = false;
    pendingApps_.clear();
    pendingModules_.clear();
    cleanupHelper();
    emit saveFinished(ok, message);
}
