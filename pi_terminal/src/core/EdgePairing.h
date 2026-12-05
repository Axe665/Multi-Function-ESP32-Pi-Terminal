#pragma once

#include <QObject>
#include <QString>
#include <QVariantMap>

// 方案 §0.1-10 / §0.2-4：端↔边配对。
// 端侧负责：显示设备公钥指纹、接收 6 位配对码、10 min 窗口、5 次失败锁定 10 min、
// 一次性会话；配对码的真正校验由边侧 API 完成（宿主拿到 code 后调用边，
// 再用 confirm() 回填结果）。配对成功后记 QSettings，掉电不丢。
class QTimer;
class QProcess;
class QNetworkAccessManager;
class QNetworkReply;
class QTemporaryDir;

class EdgePairing : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool paired READ paired NOTIFY changed)
    Q_PROPERTY(QString edgeAddress READ edgeAddress NOTIFY changed)
    Q_PROPERTY(QString deviceFingerprint READ deviceFingerprint NOTIFY changed)
    // 配对成功后的建议 endpoint（方案 §4.7/§4.5）；证书材料仍由部署提供。
    Q_PROPERTY(QString pairedEndpoint READ pairedEndpoint NOTIFY changed)
    // 配对时边签发的设备证书路径；宿主据此把 mTLS 材料接进出端链路。
    Q_PROPERTY(QString certificateFile READ certificateFile NOTIFY changed)
    Q_PROPERTY(int attemptsLeft READ attemptsLeft NOTIFY changed)
    Q_PROPERTY(qint64 lockedUntilMs READ lockedUntilMs NOTIFY changed)
    Q_PROPERTY(bool waitingConfirmation READ waitingConfirmation NOTIFY changed)
    // 真实配对（生成 CSR + POST 边）进行中：QML 用它把提交按钮置忙。
    Q_PROPERTY(bool redeeming READ redeeming NOTIFY redeemingChanged)

public:
    explicit EdgePairing(QObject *parent = nullptr);

    // 设备证书（mTLS 客户端证书）路径；指纹来自其公钥。
    void setCertificateFile(const QString &path);
    void setClockForTest(qint64 nowMs) { nowOverrideMs_ = nowMs; }

    bool paired() const { return paired_; }
    QString edgeAddress() const { return pairedAddress_; }
    QString deviceFingerprint() const;
    QString certificateFile() const { return certificateFile_; }
    QString pairedEndpoint() const;
    int attemptsLeft() const;
    qint64 lockedUntilMs() const;
    bool waitingConfirmation() const { return waitingConfirmation_; }

    // 开始一次配对（10 min 窗口）。锁定中或正在等待边确认时返回 false；
    // 窗口只由第一次 begin 设定，窗口内重复调用不续期（同一目标可继续用
    // 剩余窗口，换目标拒绝，方案 §0.2）。
    Q_INVOKABLE bool begin(const QString &edgeAddress, int windowSeconds = 600);
    // 提交 6 位码：格式/锁定/窗口校验；通过后进入 waiting_confirmation，
    // 发 codeSubmitted，由宿主调用边 API 后再 confirm()。
    Q_INVOKABLE QVariantMap submit(const QString &code);
    // 边侧结果回填：true 表示配对成功，false 记一次失败。
    Q_INVOKABLE QVariantMap confirm(bool accepted);

    // 真实配对（异步）：生成 EC P-256 设备密钥 + CSR（openssl 子进程），
    // 再 POST 边的 /pair/redeem，保存边签发的证书与本地私钥。
    //
    // 调用后立即返回，全程不跑嵌套事件循环；结果经 completed(bool, error)
    // 恰好回传一次（error 是可直接上屏的中文文案，成功时为空）。
    // 返回值 true = 已发起；false = 参数非法或已有一次配对在进行中。
    bool redeemWithEdge(const QString &baseUrl, const QString &ingestToken,
                        const QString &code);
    Q_INVOKABLE void cancel();
    // 解绑当前边：清配对状态与本地证书/私钥（不动边侧设备记录）。
    Q_INVOKABLE void unpair();
    bool redeeming() const { return redeeming_; }

    static constexpr int kMaxAttempts = 5;
    static constexpr qint64 kLockMs = 10LL * 60 * 1000;

signals:
    void changed();
    void codeSubmitted(const QString &edgeAddress, const QString &code);
    void pairedChanged(bool paired);
    void failed(const QString &errorCode);
    // 真实配对结束：成功发一次 true/空串；失败发 false/中文原因。
    void completed(bool ok, const QString &error);
    void redeemingChanged();

private:
    qint64 nowMs() const;
    void load();
    void save() const;
    void recordFailure();
    void clearPending();
    // 方案 §0.1-10：边侧确认超时也计一次失败，避免"格式正确的码无限尝试"。
    void startConfirmationTimeout();
    void stopConfirmationTimeout();

    // ---- 真实配对的异步流水线 ----
    void onCsrFinished(int exitCode);
    void postRedeemRequest(const QByteArray &csrPem);
    void onRedeemFinished();
    void finishRedeem(bool ok, const QString &error);
    void cleanupRedeem();

    QString certificateFile_;
    QString pendingAddress_;
    QString pairedAddress_;
    bool paired_ = false;
    bool waitingConfirmation_ = false;
    int attempts_ = 0;
    QTimer *confirmationTimer_ = nullptr;
    qint64 lockedUntil_ = 0;
    qint64 windowDeadlineMs_ = 0;
    qint64 nowOverrideMs_ = 0;

    bool redeeming_ = false;
    bool csrTimedOut_ = false;
    QProcess *openssl_ = nullptr;
    QTemporaryDir *privateDir_ = nullptr;
    QNetworkAccessManager *nam_ = nullptr;
    QNetworkReply *reply_ = nullptr;
    QString keyPath_;
    QString csrPath_;
    QString redeemBaseUrl_;
    QString redeemToken_;
    QString redeemCode_;
};
