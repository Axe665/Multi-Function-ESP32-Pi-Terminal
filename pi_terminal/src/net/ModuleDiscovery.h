#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

class QBluetoothDeviceDiscoveryAgent;
class QBluetoothDeviceInfo;
class QUdpSocket;
class QTimer;

// 登录后扫描周边模块（设备绑定功能 §4.5 / §5）。
//
// 两条发现路径：
//   - BLE：QBluetoothDeviceDiscoveryAgent，从广播名（`orpi-<uid>`）或厂商数据
//     里取 32 hex 的 device_uid；
//   - mDNS：手工发 `_orpi-module._tcp.local` PTR 查询，解析响应里的 PTR/SRV/TXT，
//     TXT 的 uid/mid/port/name 见设计 §3.2。
//
// 只上报 wantedUids 里的设备（避免无谓扫描结果）；两条路径都结束或超时后
// 发一次 finished()。没有 mDNS 广播的模块（模块端尚未升级）只会走 BLE，
// 查不到就安静结束，不报错。
class ModuleDiscovery : public QObject
{
    Q_OBJECT
public:
    explicit ModuleDiscovery(QObject *parent = nullptr);
    ~ModuleDiscovery() override;

    void start(const QSet<QString> &wantedUids);
    void stop();
    bool running() const { return running_; }

signals:
    void found(const QString &deviceUid, int moduleId, QString address, QString transport);
    void finished();

private:
    void startBle();
    void startMdns();
    void onBleDevice(const QBluetoothDeviceInfo &info);
    void sendMdnsQuery();
    void onMdnsReadyRead();
    void handleMdnsPacket(const QByteArray &packet);
    void report(const QString &deviceUid, int moduleId, const QString &address,
                const QString &transport);
    void finishIfDone();
    void reset();

    QSet<QString> wanted_;
    QSet<QString> reported_;
    QBluetoothDeviceDiscoveryAgent *ble_ = nullptr;
    QUdpSocket *mdns_ = nullptr;
    QTimer *bleTimeout_ = nullptr;
    QTimer *mdnsTimeout_ = nullptr;
    QTimer *mdnsQueryTimer_ = nullptr;
    // 跨包累积：一个 mDNS 响应常把 PTR/SRV/TXT 分散在多个 packet。
    QHash<QString, QStringList> txtByInstance_;
    QHash<QString, QString> addressByInstance_;
    int mdnsQueryCount_ = 0;
    bool bleDone_ = false;
    bool mdnsDone_ = false;
    bool finishedEmitted_ = false;
    bool running_ = false;
};
