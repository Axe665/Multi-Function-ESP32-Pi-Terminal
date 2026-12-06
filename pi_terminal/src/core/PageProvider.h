#pragma once
#include <QDateTime>
#include <QObject>
#include <QVariantMap>
#include <QHash>
#include <QSet>

// Host-owned session models stay valid until the QML Loader is released.
class SessionModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap data READ data NOTIFY changed)
    // 最近一次上行的时间戳（毫秒）。模块页判断「在线」必须靠新鲜度，不能只看
    // 有没有数据——拔线之后 data 还在，页面会一直显示最后那个值。
    Q_PROPERTY(qint64 lastUpdateMs READ lastUpdateMs NOTIFY changed)
public:
    explicit SessionModel(QObject *parent = nullptr) : QObject(parent) {}
    QVariantMap data() const { return data_; }
    qint64 lastUpdateMs() const { return lastUpdateMs_; }
    void update(const QVariantMap &data)
    {
        data_ = data;
        lastUpdateMs_ = QDateTime::currentMSecsSinceEpoch();
        emit changed();
    }
signals:
    void changed();
private:
    QVariantMap data_;
    qint64 lastUpdateMs_ = 0;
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
