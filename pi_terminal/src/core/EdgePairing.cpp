#include "core/EdgePairing.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <QSslCertificate>
#include <QSslKey>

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
    return base + QStringLiteral("/v1/model/trend");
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
    if (edgeAddress.trimmed().isEmpty() || windowSeconds <= 0) return false;
    if (nowMs() < lockedUntil_) return false;
    pendingAddress_ = edgeAddress.trimmed();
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
        recordFailure();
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

void EdgePairing::cancel()
{
    clearPending();
    emit changed();
}
