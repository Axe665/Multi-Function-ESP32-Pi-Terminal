#pragma once
#include "TransportBase.h"

#include <QBluetoothDeviceDiscoveryAgent>
#include <QBluetoothDeviceInfo>
#include <QLowEnergyController>
#include <QLowEnergyService>
#include <QTimer>

#include <QByteArray>
#include <functional>

// 业务数据面：BLE（docs/design/module-ble-transport.md §3 / §3.1）。
//
// 两层认证，缺一不可：
//   1) 链路层必须已配对（BlueZ pairingStatus == Paired；启动时通过
//      BluetoothManager::ensurePaired(address, cb) 确保），否则不写 feature；
//   2) 应用层挑战-响应：连接后先发 32 字节 challenge，模块回
//      HMAC-SHA256(k, challenge || module_id || boot_id)；**通过前不发送
//      任何业务数据**。密钥 k 由宿主经 LAN TLS 配对（ble_pair）下发并存入
//      本机密钥存储，只在内存传给本 transport。
//
// 错误分类（宿主回退判据，§1.1）：
//   - linkFailure：发现超时、连接失败、写超时、链路层配对失败/超时、对端断开；
//     双模可据此回退到 LAN。
//   - securityFailure：会话密钥缺失（TRANSPORT_SECURITY_REQUIRED）、挑战-响应
//     HMAC 不匹配、认证超时、认证前收到业务数据；宿主不得回退，直接报错。
//
// 单条业务 payload ≤512 字节（§0.8.4），内部按 20 字节分片，对上层透明。
class BleTransport : public TransportBase {
    Q_OBJECT
public:
    explicit BleTransport(QObject *parent = nullptr);
    ~BleTransport() override;
    void start(const QJsonObject &config);
    bool sendData(const QByteArray &payload) override { return send(payload); }
    void close() override;
    bool send(const QByteArray &payload);

    // 应用层认证是否已通过；未通过前 sendData() 一律返回 false。
    bool authenticated() const { return authenticated_; }
    QString lastAuthError() const { return lastAuthError_; }

    // 供测试注入固定 challenge，避免随机性使断言不稳定。
    void setChallengeForTest(const QByteArray &challenge);
    // 仅测试：把一条 ≤20 字节的 GATT 分片喂进接收重组路径，验证挑战-响应
    // 接受/拒绝、认证前收到业务数据拒绝等；无蓝牙硬件也可覆盖。
    void feedFragmentForTest(const QByteArray &fragment) { receive(fragment); }

    // 链路层配对钩子。默认走 BluetoothManager::instance().ensurePaired；测试可注入
    // 一个立即/延迟回调的假实现（x86 无蓝牙硬件时验证错误分类与回调生命周期）。
    using PairingHandler = std::function<void(const QString &address,
                                              std::function<void(bool, const QString &)> callback)>;
    void setPairingHandler(PairingHandler handler) { pairingHandler_ = std::move(handler); }
    // 仅测试：替换真实 BLE 发现流程（start() 会先完成链路层配对，再进入发现）。
    void setDiscoveryStarterForTest(std::function<void()> starter)
    { discoveryStarterForTest_ = std::move(starter); }

signals:
    // 应用层认证失败（含 3 次重试上限、未配对、密钥缺失）。
    void authenticationFailed(QString reason);
    void authenticationSucceeded();
    // 链路层/传输层链路错误：宿主可回退（双模）。
    void linkFailure(QString reason);
    // 安全错误：宿主不得回退。code 是稳定错误码（TRANSPORT_SECURITY_REQUIRED /
    // CHALLENGE_RESPONSE_MISMATCH 等），可写日志，不含密钥。
    void securityFailure(QString reason, QString code);
    // 链路层配对（BlueZ ensurePaired）状态，UI/日志用。
    void pairingStarted();
    void pairingFinished(bool ok, QString reason);

private:
    void found(const QBluetoothDeviceInfo &info);
    void receive(const QByteArray &fragment);
    void beginChallenge();
    void beginDiscovery();
    void failAuth(const QString &reason, const QString &code);
    void failLink(const QString &reason);
    // 认证帧走同一分片通道，但不受 512 字节业务上限约束。
    bool sendRaw(const QByteArray &payload);
    static QByteArray hmacResponse(const QByteArray &key, const QByteArray &challenge,
                                   const QString &moduleId, const QString &bootId);

    QBluetoothDeviceDiscoveryAgent discovery_;
    QLowEnergyController *controller_ = nullptr;
    QLowEnergyService *service_ = nullptr;
    QLowEnergyCharacteristic tx_, rx_;
    QJsonObject config_;
    QTimer timer_, pump_;
    QTimer discoveryTimeout_;
    QTimer authTimeout_;
    QList<QByteArray> pending_;
    QTimer writeTimeout_;
    bool writeInFlight_ = false;
    int writeFailures_ = 0;
    QByteArray assembling_;
    quint16 sendId_ = 0, receiveId_ = 0, next_ = 0, count_ = 0;
    bool ready_ = false;

    // 应用层认证状态
    bool authenticated_ = false;
    int authAttempts_ = 0;
    QByteArray challenge_;
    QByteArray sessionKey_;      // 来自配对下发，只在内存
    QString moduleId_;
    QString bootId_;
    QString lastAuthError_;
    static constexpr int kMaxAuthAttempts = 3;
    static constexpr int kMaxBusinessBytes = 512;
    static constexpr int kAuthTimeoutMs = 10000;

    PairingHandler pairingHandler_;
    std::function<void()> discoveryStarterForTest_;
    bool pairing_ = false;
    // start()/close() 的代数：链路层配对是异步回调，旧回调不得影响新一次 start。
    quint64 startToken_ = 0;
};
