#include "core/EdgePairing.h"
#include "i18n/Translations.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QSettings>
#include <QDebug>
#include <QTimer>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QSysInfo>
#include <QDir>
#include <QProcess>
#include <QTemporaryDir>

#if defined(TERMINAL_HAVE_MBEDTLS)
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_csr.h>
#endif

namespace {
constexpr auto kSettingsGroup = "edge/pairing";
}

EdgePairing::EdgePairing(QObject *parent) : QObject(parent)
{
    load();
}

void EdgePairing::setCertificateFile(const QString &path)
{
    certificateFile_ = path;
    emit changed();
}

qint64 EdgePairing::nowMs() const
{
    return nowOverrideMs_ > 0 ? nowOverrideMs_ : QDateTime::currentMSecsSinceEpoch();
}

QString EdgePairing::deviceFingerprint() const
{
    if (certificateFile_.isEmpty()) return {};
    QFile file(certificateFile_);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QList<QSslCertificate> chain = QSslCertificate::fromData(file.readAll(), QSsl::Pem);
    if (chain.isEmpty()) return {};
    const QByteArray der = chain.first().publicKey().toDer();
    if (der.isEmpty()) return {};
    const QByteArray digest = QCryptographicHash::hash(der, QCryptographicHash::Sha256);
    // 与 subject 一致：8 字节 → 16 hex。
    return QString::fromLatin1(digest.left(8).toHex());
}

QString EdgePairing::pairedEndpoint() const
{
    if (!paired_ || pairedAddress_.isEmpty()) return {};
    const QString base = pairedAddress_.startsWith(QLatin1String("http"))
                             ? pairedAddress_
                             : QStringLiteral("https://") + pairedAddress_;
    QUrl url(base);
    // 边的 HTTPS 建议入口固定在 8443（§4.7：端只允许局域网 + 443/8443）。
    // 端口必须**无条件**覆盖：配对时用户填的是管理 API 地址（实测存的是
    // 192.168.77.2:8001，那是明文端口），照抄它拼出 https://...:8001 永远连不上。
    // 旧实现连端口都不补，默认 443 同样没有监听。两种情况都是「配对成功但
    // 出端从未工作过」。
    url.setPort(8443);
    url.setPath(QStringLiteral("/v1/model/trend"));
    return url.toString();
}

int EdgePairing::attemptsLeft() const
{
    return qMax(0, kMaxAttempts - attempts_);
}

qint64 EdgePairing::lockedUntilMs() const
{
    return lockedUntil_;
}

void EdgePairing::load()
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    pairedAddress_ = settings.value(QStringLiteral("address")).toString();
    paired_ = settings.value(QStringLiteral("paired"), false).toBool() && !pairedAddress_.isEmpty();
    attempts_ = settings.value(QStringLiteral("attempts"), 0).toInt();
    lockedUntil_ = settings.value(QStringLiteral("locked_until"), 0).toLongLong();
    // 配对时边签发的设备证书要读回来：原来只写不读，重启后 mTLS 材料丢失，
    // 「配对成功」的状态还在但客户端证书没了（§5.9 发现后仍走 mTLS）。
    const QString savedCert = settings.value(QStringLiteral("certificate_file")).toString();
    if (!savedCert.isEmpty() && QFileInfo::exists(savedCert))
        certificateFile_ = savedCert;
    else
        certificateFile_.clear();
    settings.endGroup();
    // 锁定已过期：清空失败计数，允许重新开始。
    if (lockedUntil_ > 0 && nowMs() >= lockedUntil_) {
        attempts_ = 0;
        lockedUntil_ = 0;
        save();
    }
}

void EdgePairing::save() const
{
    QSettings settings;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    settings.setValue(QStringLiteral("address"), pairedAddress_);
    settings.setValue(QStringLiteral("paired"), paired_);
    settings.setValue(QStringLiteral("attempts"), attempts_);
    settings.setValue(QStringLiteral("locked_until"), lockedUntil_);
    settings.endGroup();
    settings.sync();
}

void EdgePairing::recordFailure()
{
    ++attempts_;
    if (attempts_ >= kMaxAttempts) {
        lockedUntil_ = nowMs() + kLockMs;
        attempts_ = kMaxAttempts;
    }
    save();
}

void EdgePairing::stopConfirmationTimeout()
{
    if (confirmationTimer_) confirmationTimer_->stop();
}

void EdgePairing::startConfirmationTimeout()
{
    if (!confirmationTimer_) {
        confirmationTimer_ = new QTimer(this);
        confirmationTimer_->setSingleShot(true);
        connect(confirmationTimer_, &QTimer::timeout, this, [this] {
            if (!waitingConfirmation_) return;
            // 边侧一直不回填：按一次失败处理，5 次后锁定。
            confirm(false);
        });
    }
    // 边侧 API 未定时给 30 s；收到 confirm 会停表。
    confirmationTimer_->start(30000);
}

void EdgePairing::clearPending()
{
    stopConfirmationTimeout();
    pendingAddress_.clear();
    waitingConfirmation_ = false;
    windowDeadlineMs_ = 0;
}

bool EdgePairing::begin(const QString &edgeAddress, int windowSeconds)
{
    const QString address = edgeAddress.trimmed();
    if (address.isEmpty() || windowSeconds <= 0) return false;
    if (nowMs() < lockedUntil_) return false;
    // 方案 §0.2：配对码 6 位、10 min 窗口、一次性。原实现每次 begin 都重设
    // windowDeadlineMs_，调用方可以反复 begin 把窗口无限续期。现在窗口只由
    // 第一次 begin 设定：窗口未到期时再 begin 不刷新 deadline，只允许同一
    // 目标继续使用剩余窗口（配对被拒后重开对话框）；换目标一律拒绝。
    // 窗口到期或显式 cancel() 后才算开始新的一次配对。
    if (waitingConfirmation_) return false;
    if (windowDeadlineMs_ > 0 && nowMs() < windowDeadlineMs_)
        return pendingAddress_ == address;
    pendingAddress_ = address;
    waitingConfirmation_ = false;
    windowDeadlineMs_ = nowMs() + static_cast<qint64>(windowSeconds) * 1000;
    emit changed();
    return true;
}

QVariantMap EdgePairing::submit(const QString &code)
{
    const auto fail = [this](const QString &error) {
        emit failed(error);
        return QVariantMap{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), error},
                           {QStringLiteral("attempts_left"), attemptsLeft()},
                           {QStringLiteral("locked_until"), lockedUntil_}};
    };
    if (waitingConfirmation_) return fail(QStringLiteral("ALREADY_WAITING"));
    if (pendingAddress_.isEmpty()) return fail(QStringLiteral("NOT_STARTED"));
    if (nowMs() < lockedUntil_) return fail(QStringLiteral("LOCKED"));
    if (windowDeadlineMs_ > 0 && nowMs() > windowDeadlineMs_) {
        clearPending();
        emit changed();
        return fail(QStringLiteral("EXPIRED"));
    }
    static const QRegularExpression pattern(QStringLiteral("^[0-9]{6}$"));
    if (!pattern.match(code.trimmed()).hasMatch()) {
        // 方案 §0.2：5 次失败锁定是针对「向边侧猜码」的暴力破解。格式错误
        // 根本不会发到边，原实现也扣一次失败/触发锁定，既误伤用户，又让
        // 攻击者用垃圾输入把合法用户锁死。这里只提示格式，不消耗次数。
        return fail(QStringLiteral("INVALID_CODE"));
    }
    // 本地格式通过：交给宿主调边侧 API，结果用 confirm() 回填。
    waitingConfirmation_ = true;
    startConfirmationTimeout();
    emit changed();
    emit codeSubmitted(pendingAddress_, code.trimmed());
    return QVariantMap{{QStringLiteral("ok"), true},
                       {QStringLiteral("status"), QStringLiteral("waiting_confirmation")},
                       {QStringLiteral("attempts_left"), attemptsLeft()},
                       {QStringLiteral("locked_until"), lockedUntil_}};
}

QVariantMap EdgePairing::confirm(bool accepted)
{
    if (pendingAddress_.isEmpty() || !waitingConfirmation_) {
        return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("NOT_WAITING")}};
    }
    stopConfirmationTimeout();
    if (accepted) {
        pairedAddress_ = pendingAddress_;
        paired_ = true;
        attempts_ = 0;
        lockedUntil_ = 0;
        clearPending();
        save();
        emit changed();
        emit pairedChanged(true);
        return {{QStringLiteral("ok"), true}, {QStringLiteral("address"), pairedAddress_}};
    }
    waitingConfirmation_ = false;
    recordFailure();
    emit changed();
    return {{QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("REJECTED")},
            {QStringLiteral("attempts_left"), attemptsLeft()},
            {QStringLiteral("locked_until"), lockedUntil_}};
}

bool EdgePairing::redeemWithEdge(const QString &baseUrl, const QString &ingestToken,
                                 const QString &code)
{
    // 异步流水线：openssl 生成 CSR → 读文件 → POST 边 → 保存证书。
    // 全程不跑嵌套事件循环，每一步都由 started/finished/HTTP finished 驱动，
    // GUI 线程在等待期间保持可交互（旧实现最坏同步卡 16 s）。
    if (redeeming_) return false;
    if (baseUrl.isEmpty()) {
        emit completed(false, i18n::t(QStringLiteral("边地址为空")));
        return false;
    }
    // 方案 §8.4「Information disclosure：密钥不落盘」：原实现把设备私钥固定写到
    // /tmp/orpi-edge-pair.key（路径可预测、-nodes 无口令、只删成功路径），
    // waitForFinished 失败/文件打不开时直接 return，私钥留在 /tmp；同机其他用户
    // 还能预建同名文件或符号链接劫持写入。现在改为 0700 随机临时目录
    // （QTemporaryDir，文件名随机）+ 随机文件名，私钥只在生成 CSR 的几秒内存在，
    // 任意失败分支都会由 RAII 删掉整个目录。
    privateDir_ = new QTemporaryDir(QDir::tempPath() + QStringLiteral("/orpi-pair-XXXXXX"));
    if (!privateDir_->isValid()) {
        // 此时 redeeming_ 还没置真，不能走 finishRedeem（它只收尾在途流程）：
        // 直接清掉半成品临时目录并把失败发出去。
        delete privateDir_;
        privateDir_ = nullptr;
        emit completed(false, i18n::t(QStringLiteral("无法创建临时目录")));
        return false;
    }
    keyPath_ = privateDir_->filePath(QStringLiteral("device.key"));
    csrPath_ = privateDir_->filePath(QStringLiteral("device.csr"));
    redeemBaseUrl_ = baseUrl;
    redeemToken_ = ingestToken;
    redeemCode_ = code;
    redeeming_ = true;
    csrTimedOut_ = false;
    emit redeemingChanged();

    // 用系统 openssl 生成标准 CSR：mbedTLS 的 x509write_csr 产出会被
    // 边侧 Python cryptography 判成 "Csr::signature_alg ExtraData"。
    openssl_ = new QProcess(this);
    connect(openssl_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!openssl_ || error != QProcess::FailedToStart) return;
        finishRedeem(false, i18n::t(QStringLiteral("无法启动 openssl：%1")).arg(openssl_->errorString()));
    });
    connect(openssl_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int exitCode, QProcess::ExitStatus) { onCsrFinished(exitCode); });
    // 8 s 上限，与旧 waitForFinished(8000) 一致：超时 kill 后由 finished 收尾。
    QTimer::singleShot(8000, this, [this] {
        if (!openssl_ || openssl_->state() == QProcess::NotRunning) return;
        csrTimedOut_ = true;
        openssl_->kill();
    });
    openssl_->start(QStringLiteral("openssl"),
                    {QStringLiteral("req"), QStringLiteral("-new"),
                     QStringLiteral("-newkey"), QStringLiteral("ec"),
                     QStringLiteral("-pkeyopt"), QStringLiteral("ec_paramgen_curve:P-256"),
                     QStringLiteral("-nodes"),
                     QStringLiteral("-keyout"), keyPath_,
                     QStringLiteral("-out"), csrPath_,
                     QStringLiteral("-subj"), QStringLiteral("/CN=") + QSysInfo::machineHostName()});
    return true;
}

void EdgePairing::onCsrFinished(int exitCode)
{
    if (!redeeming_ || !openssl_) return;
    const QString stderrText = QString::fromUtf8(openssl_->readAllStandardError()).left(160);
    // 正在发信号的 QProcess 不能当场 delete：断开连接后交给事件循环销毁。
    QProcess *process = openssl_;
    openssl_ = nullptr;
    process->disconnect(this);
    process->deleteLater();
    if (csrTimedOut_) {
        finishRedeem(false, i18n::t(QStringLiteral("生成 CSR 超时")));
        return;
    }
    if (exitCode != 0) {
        finishRedeem(false, i18n::t(QStringLiteral("生成 CSR 失败：%1")).arg(stderrText));
        return;
    }
    QFile keyFile(keyPath_);
    QFile csrFile(csrPath_);
    if (!keyFile.open(QIODevice::ReadOnly) || !csrFile.open(QIODevice::ReadOnly)) {
        finishRedeem(false, i18n::t(QStringLiteral("读取 CSR/私钥失败")));
        return;
    }
    // openssl 写私钥的权限受 umask 影响，这里显式收紧到 0600（目录本身 0700）。
    QFile::setPermissions(keyPath_, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const QByteArray csrPem = csrFile.readAll();
    keyFile.close();
    csrFile.close();
    // 不再需要显式删除：privateDir_ 在收尾时整体清理（成功与失败路径一致）。
    if (csrPem.isEmpty()) {
        finishRedeem(false, i18n::t(QStringLiteral("CSR 为空")));
        return;
    }
    postRedeemRequest(csrPem);
}

void EdgePairing::postRedeemRequest(const QByteArray &csrPem)
{
    if (!redeeming_) return;
    nam_ = new QNetworkAccessManager(this);
    QNetworkRequest request(QUrl(redeemBaseUrl_ + QStringLiteral("/api/v1/pair/redeem")));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    // 边是内网自签 CA（cloud-ca / edge-ca 都不在系统根证书里），必须显式信任，
    // 否则 QNetworkAccessManager 按系统根校验直接失败 —— 配对永远报网络错误。
    // CA 与出端链路共用同一个部署变量，避免两套信任根。
    {
        const QString caPath = qEnvironmentVariable("ORANGE_PI_L1OUT_CA").trimmed();
        if (!caPath.isEmpty()) {
            QFile caFile(caPath);
            if (caFile.open(QIODevice::ReadOnly)) {
                const QList<QSslCertificate> cas =
                    QSslCertificate::fromData(caFile.readAll(), QSsl::Pem);
                if (!cas.isEmpty()) {
                    QSslConfiguration ssl = request.sslConfiguration();
                    ssl.setCaCertificates(cas);
                    request.setSslConfiguration(ssl);
                }
            }
        }
    }
    if (!redeemToken_.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + redeemToken_.toUtf8());
    // 8 s 总预算（连接 + 传输），与旧 QEventLoop 里那个 8 s 定时器等价。
    // 超时后 reply 以 OperationCanceledError 结束，finished 仍然会到。
    request.setTransferTimeout(8000);
    const QJsonObject body{{QStringLiteral("code"), redeemCode_},
                           {QStringLiteral("csr"), QString::fromUtf8(csrPem)}};
    reply_ = nam_->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply_, &QNetworkReply::finished, this, &EdgePairing::onRedeemFinished);
}

void EdgePairing::onRedeemFinished()
{
    QNetworkReply *reply = reply_;
    if (!reply || !redeeming_) return;
    reply_ = nullptr;
    const QNetworkReply::NetworkError networkError = reply->error();
    const QString networkErrorText = reply->errorString();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray payload = reply->readAll();
    reply->deleteLater();

    if (networkError == QNetworkReply::OperationCanceledError) {
        finishRedeem(false, i18n::t(QStringLiteral("边响应超时")));
        return;
    }
    if (status != 200) {
        const QJsonObject err = QJsonDocument::fromJson(payload).object();
        const QString detail = err.value(QStringLiteral("detail")).toString();
        if (!detail.isEmpty()) {
            finishRedeem(false, detail);
        } else if (status == 0) {
            // 没拿到 HTTP 状态码：连接被拒/DNS/证书问题，把真实原因带给界面。
            finishRedeem(false, networkErrorText.isEmpty()
                                    ? i18n::t(QStringLiteral("连不上边"))
                                    : networkErrorText);
        } else {
            finishRedeem(false, i18n::t(QStringLiteral("边返回 %1")).arg(status));
        }
        return;
    }
    const QJsonObject result = QJsonDocument::fromJson(payload).object();
    const QByteArray certPem = result.value(QStringLiteral("cert_pem")).toString().toUtf8();
    if (certPem.isEmpty()) {
        finishRedeem(false, i18n::t(QStringLiteral("边没有返回证书")));
        return;
    }

    // 私钥还留在临时目录里（RAII 即将删除），成功路径在这里读出来落盘。
    QFile keyFile(keyPath_);
    if (!keyFile.open(QIODevice::ReadOnly)) {
        finishRedeem(false, i18n::t(QStringLiteral("无法保存设备私钥")));
        return;
    }
    const QByteArray keyPem = keyFile.readAll();
    keyFile.close();
    if (keyPem.isEmpty()) {
        finishRedeem(false, i18n::t(QStringLiteral("无法保存设备私钥")));
        return;
    }

    // 保存到用户配置目录（私钥 0600）
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    QDir().mkpath(dir);
    const QString savedKey = dir + QStringLiteral("/edge-device.key");
    const QString savedCert = dir + QStringLiteral("/edge-device.crt");
    {
        QFile out(savedKey);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            finishRedeem(false, i18n::t(QStringLiteral("无法保存设备私钥")));
            return;
        }
        // 打开后立刻收紧，避免 umask=0644 时私钥在落盘瞬间对同机用户可读。
        QFile::setPermissions(savedKey, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const bool written = out.write(keyPem) == keyPem.size();
        out.close();
        if (!written) {
            QFile::remove(savedKey);
            finishRedeem(false, i18n::t(QStringLiteral("无法保存设备私钥")));
            return;
        }
    }
    {
        QFile out(savedCert);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            // 证书写失败时不能把刚保存的私钥留成孤儿文件。
            QFile::remove(savedKey);
            finishRedeem(false, i18n::t(QStringLiteral("无法保存设备证书")));
            return;
        }
        const bool written = out.write(certPem) == certPem.size();
        out.close();
        if (!written) {
            QFile::remove(savedKey);
            QFile::remove(savedCert);
            finishRedeem(false, i18n::t(QStringLiteral("无法保存设备证书")));
            return;
        }
    }
    certificateFile_ = savedCert;
    QSettings settings;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    settings.setValue(QStringLiteral("certificate_file"), savedCert);
    settings.setValue(QStringLiteral("device_id"), result.value(QStringLiteral("device_id")).toString());
    settings.endGroup();
    emit changed();
    finishRedeem(true, QString());
}

void EdgePairing::cleanupRedeem()
{
    if (reply_) {
        QNetworkReply *reply = reply_;
        reply_ = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (nam_) {
        QNetworkAccessManager *nam = nam_;
        nam_ = nullptr;
        nam->deleteLater();
    }
    if (openssl_) {
        QProcess *process = openssl_;
        openssl_ = nullptr;
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning) process->kill();
        process->deleteLater();
    }
    delete privateDir_;
    privateDir_ = nullptr;
    keyPath_.clear();
    csrPath_.clear();
    redeemBaseUrl_.clear();
    redeemToken_.clear();
    redeemCode_.clear();
}

void EdgePairing::finishRedeem(bool ok, const QString &error)
{
    if (!redeeming_) return;
    redeeming_ = false;
    cleanupRedeem();
    emit redeemingChanged();
    if (!ok) qWarning().noquote() << "edge pairing: redeem failed:" << error;
    emit completed(ok, error);
}

void EdgePairing::unpair()
{
    // 解绑：彻底清掉配对状态与本地签发材料。
    // 不动边侧的设备记录（那是边管理员的范围），但本地必须清干净，
    // 否则 L1OutClient 会继续拿旧证书跑 mTLS，「已断开」只是 UI 上的字。
    //
    // 在途的真实兑换要一并中止：否则它完成时会把刚清掉的证书路径/配对状态
    // 又写回来，界面显示「已断开」但端仍在用旧证书。
    if (redeeming_) {
        redeeming_ = false;
        cleanupRedeem();
        emit redeemingChanged();
    }
    const QString certPath = certificateFile_;
    paired_ = false;
    pairedAddress_.clear();
    certificateFile_.clear();
    attempts_ = 0;
    lockedUntil_ = 0;
    windowDeadlineMs_ = 0;
    pendingAddress_.clear();
    waitingConfirmation_ = false;

    QSettings settings;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    settings.remove(QString());
    settings.endGroup();
    settings.sync();

    if (!certPath.isEmpty()) {
        QFile::remove(certPath);
        QString keyPath = certPath;
        keyPath.replace(QStringLiteral(".crt"), QStringLiteral(".key"));
        QFile::remove(keyPath);
    }
    emit changed();
    emit pairedChanged(false);
}

void EdgePairing::cancel()
{
    // 真实兑换还在跑时一并中止：断开 reply/openssl 连接、清临时目录。
    // 不发 completed —— 用户主动取消不算一次失败，宿主也不能据此 confirm(false)。
    if (redeeming_) {
        redeeming_ = false;
        cleanupRedeem();
        emit redeemingChanged();
    }
    clearPending();
    emit changed();
}
