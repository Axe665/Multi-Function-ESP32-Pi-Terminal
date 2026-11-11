#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

class QProcess;

namespace hypervisor {

// 方案 v2.3(1) §5.9：端的 mDNS 广播 `_orpi-device._tcp`
// （TXT = v,id,model,fw,port），供边发现"待接入设备"。
//
// 只做广播，不参与信任判定：边发现之后仍走 CA 指纹 + 配对码 + mTLS。
// 用系统 avahi-publish-service（与 EdgeDiscovery 用 avahi-browse 对称），
// 没装 avahi-utils 时降级为「不广播」，并在 health 里如实报告。
class DeviceAdvertiser : public QObject {
    Q_OBJECT
public:
    struct Config {
        QString deviceId;
        QString model;
        QString firmware;
        quint16 port = 8883;
        bool enabled = true;
    };

    explicit DeviceAdvertiser(QObject *parent = nullptr);
    ~DeviceAdvertiser() override;

    QStringList start(const Config &config);
    void stop();
    bool advertising() const { return process_ != nullptr; }
    QString lastError() const { return lastError_; }
    Config config() const { return config_; }

    // 纯函数：avahi-publish-service 的参数；单测直接比这串。
    static QStringList arguments(const Config &config);
    static QString serviceType() { return QStringLiteral("_orpi-device._tcp"); }
    // 硬件型号：优先设备树，其次发行版信息（都没有时给 "terminal"）。
    static QString detectModel();

private:
    QProcess *process_ = nullptr;
    Config config_;
    QString lastError_;
};

}  // namespace hypervisor
