#pragma once

#include "core/LaneGate.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>

#include <functional>
#include <utility>

namespace security {

// 宿主侧的 worker 客户端（T-11）。
//
// 宿主不再 QLibrary 加载模块 .so，而是：
// 1. 经 systemctl 起 orange-pi-worker@<session>.service（DynamicUser=yes）
// 2. 通过该单元 RuntimeDirectory 下的 Unix socket 发 p0-worker-v1 请求
//
// 为什么必须走 systemd 而不是裸 QProcess：
// unit 才提供 DynamicUser/PrivateNetwork/ProtectHome 等隔离；
// 裸 QProcess 起的进程与宿主同 UID、同网络，等于没隔离。
//
// 为什么不是 stdin/stdout：
// `systemd-run --pipe` 在非特权用户下不可用（exit 217），而运行期不得提权；
// Unix socket 能在保持 DynamicUser 的同时让宿主以普通用户连上。
//
// §E-1：**所有方法都不阻塞调用线程**。旧实现在 request() 里用
// waitForBytesWritten/waitForReadyRead 忙等最多 5 s，worker 卡死时 GUI
// 线程会一起冻结。现在整个流程是事件驱动的：
//   start() 提交后立即返回，结果经 started(ok, code) 信号回传；
//   sendData()/invokeAction() 只写帧，失败经 requestFailed 信号上报。
// 宿主（ModuleManager/ConnectionManager）必须按信号处理"加载中→已加载"。
//
// shortcut: 本机无 systemd unit 时降级为直接起 worker 二进制并标记 degraded，
// Pi 上必须用 systemctl 路径；degraded 状态不得写入验收证据
class ModuleWorkerClient : public QObject {
    Q_OBJECT
public:
    explicit ModuleWorkerClient(QObject *parent = nullptr);
    ~ModuleWorkerClient() override;

    // 发起加载（不阻塞）。返回 false 只表示参数/环境错误、未发起；
    // true 表示已进入异步流程，成败由 started(ok, errorCode) 回传。
    bool start(const QString &session, const QString &libraryPath, const QJsonObject &transport);
    // 停止（不阻塞）：尽力通知 worker、断开 socket、systemctl stop 交给 detached 子进程。
    void stop();
    bool isRunning() const;

    // 业务数据（≤512 字节，由调用方 LaneGate 先判）。写帧成功即 true；
    // worker 侧的拒绝经 requestFailed("publishSample", code) 异步上报。
    bool sendData(const QByteArray &payload);

    // 模块自定义动作（§8.4 白名单 ID）。调用方必须先用 manifest 的
    // actions 白名单校验过；本方法只保证传输与长度。
    bool invokeAction(const QString &action);

    // 宿主告知 worker 当前业务 lane（1=BLE / 2=LAN）。worker 据此调用
    // pi_module_on_transport_connected，并让后续 on_data/send_data 使用实际 lane
    // （此前 worker 固定按 2 处理，BLE 会话上的模块动作会走错链路）。
    bool notifyTransport(int transport);

    // worker 内 C 模块发起的 appRequest（network/file）。handler 返回
    // {response: "<json string>"}；由 ModuleManager 注入。
    using AppRequestHandler = std::function<QJsonObject(const QJsonObject &body)>;
    void setAppRequestHandler(AppRequestHandler handler) { appRequestHandler_ = std::move(handler); }

    QString errorCode() const { return errorCode_; }
    QString lastError() const { return lastError_; }

    // true 表示没走 systemctl（本机无 systemd 时的降级），不得当作隔离证据。
    bool degraded() const { return degraded_; }

    // 诊断用：当前会话名（空表示未持有会话）。
    QString sessionName() const { return session_; }

signals:
    // §E-1：异步加载结果。ok=false 时 errorCode 给出原因
    // （ABI_VERSION_MISMATCH / LIBRARY_UNAVAILABLE / ATTACH_REJECTED /
    //   WORKER_UNAVAILABLE / TIMEOUT / INVALID_MESSAGE）。
    void started(bool ok, QString errorCode);
    // worker 主动上报的事件（reportState）
    void eventReceived(QString type, QString json);
    // 模块经 pi_host_services.send_data 下发的业务帧（插件 → 模块设备）。
    // transport 是插件自报的链路（1=BLE/2=LAN，0=未指定，由宿主按会话推断）。
    // 宿主收到后必须转发到该会话的传输层，不能只记日志。
    void downlinkRequested(int transport, QByteArray payload);
    // worker 崩溃：宿主必须存活，只报告。
    void workerExited(int code);
    // §E-4：异步请求失败（业务数据/动作被 worker 拒绝，或收到非法帧）。
    void requestFailed(QString op, QString errorCode);

private:
    enum class Phase { Idle, Probing, StartingUnit, StartingWorker, Connecting, Loading };

    void setError(const QString &code, const QString &message = QString());
    void finishStart(bool ok);
    // start() 的后半段：旧 unit 已确认停掉（或本来就没有旧会话）之后才拉起新 worker。
    // 抽出来是为了让 systemctl stop 走异步 finished 回调，不在 GUI 线程 waitForFinished。
    void beginWorkerSession();
    void startDegradedWorker();
    void tryConnect();
    void onSocketConnected();
    void onSocketError();
    void onSocketReadyRead();
    void onProcessStarted();
    void onProcessFinished(int code);
    void onProcessError();
    void onConnectTimeout();
    void dispatch(const QJsonObject &message);
    bool writeFrame(const QJsonObject &request);

    QLocalSocket *socket_ = nullptr;
    QProcess *process_ = nullptr;
    QByteArray buffer_;
    QJsonObject transport_;
    QString session_, unitName_, socketPath_, libraryPath_;
    QString errorCode_, lastError_;
    bool degraded_ = false;
    quint64 nextRequestId_ = 1;
    quint64 loadRequestId_ = 0;
    Phase phase_ = Phase::Idle;
    QTimer connectTimeout_;
    QElapsedTimer connectElapsed_;
    // start()/stop() 的竞态序号：等待旧 unit 停止期间若被 stop()，异步回来时
    // 不能把新会话又拉起来。start() 递增、stop() 递增，回调里比对。
    quint64 startToken_ = 0;
    AppRequestHandler appRequestHandler_;
};

}  // namespace security
