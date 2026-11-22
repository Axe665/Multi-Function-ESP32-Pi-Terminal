#pragma once
#include <QObject>
#include <QVariantMap>
#include <QHash>
#include <QSet>

// Host-owned session models stay valid until the QML Loader is released.
class SessionModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap data READ data NOTIFY changed)
public:
    explicit SessionModel(QObject *parent = nullptr) : QObject(parent) {}
    QVariantMap data() const { return data_; }
    void update(const QVariantMap &data) { data_ = data; emit changed(); }
signals:
    void changed();
private:
    QVariantMap data_;
};
class PageProvider : public QObject {
    Q_OBJECT
public:
    explicit PageProvider(QObject *parent = nullptr) : QObject(parent) {}
    void registerPage(const QString &instance, const QString &url);
    // 设备直连模块（自带业务服务端）的会话模型由宿主提供，不由本类创建：
    // 数据来源是宿主拉起的设备通道，生命周期跟着宿主，这里只登记引用。
    void registerExternalModel(const QString &instance, QObject *model);
    void update(const QString &instance, const QVariantMap &data);
    void remove(const QString &instance);
    Q_INVOKABLE QString page(const QString &instance) const { return urls_.value(instance); }
    Q_INVOKABLE QObject *model(const QString &instance) const { return models_.value(instance); }
private:
    QHash<QString, QString> urls_;
    QHash<QString, QObject *> models_;
    // 本类自己 new 出来的模型才由本类删除；外部登记的模型归外部所有。
    QSet<QString> owned_;
};
