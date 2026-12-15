#pragma once
#include <QByteArray>
#include <QHostAddress>
#include <QObject>
#include <QSettings>
#include <QString>
#include <QTimer>
#include <QVariantMap>

class HttpDeviceClient;

// 历史遗留：设备直连时代的红外护栏独立面板控制器。当前终端生产不再加载，
// 只保留给旧测试与历史参考；标准模块页面见 modules/xiaotian/qml/ModulePage.qml。
//
// 传输层是 HttpDeviceClient：进程内 QSslSocket + 证书指纹钉扎，和
// HotspotLanTransport 用同一套信任模型，只是应用层换成 HTTP JSON-RPC。
// 早期版本这里是 QProcess 拉一个 Python worker，换成进程内实现后：
//   · Pi 上不再需要 python3 运行时；（脚本随后被删掉）
//   · 不再有 stdin/stdout 的行协议，也没有子进程崩溃后「已退出」的哑状态；
//   · 轮询与命令走同一条连接路径，错误分类统一（PIN_MISMATCH / TIMEOUT …）。
class IRController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap data READ data NOTIFY changed)
    Q_PROPERTY(QVariantMap placement READ placement NOTIFY placementChanged)
    Q_PROPERTY(bool online READ online NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool authenticated READ authenticated NOTIFY changed)
    Q_PROPERTY(bool demo READ demo CONSTANT)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    // 整机电量走桥板的 MAX17043（模块自己不报电量）。由宿主在 batteryReported
    // 里写进来，页面用它填「电量」卡并标明来源，避免和模块自报字段混淆。
    Q_PROPERTY(int hostBatteryPercent READ hostBatteryPercent NOTIFY changed)
    Q_PROPERTY(bool hostBatteryValid READ hostBatteryValid NOTIFY changed)
public:
    explicit IRController(bool demo, QObject *parent=nullptr);
    ~IRController() override;
    QVariantMap data() const { return m_data; }
    QVariantMap placement() const { return m_placement; }
    bool online() const { return m_online; }
    bool busy() const { return m_busy; }
    bool authenticated() const { return m_authenticated; }
    bool demo() const { return m_demo; }
    QString message() const { return m_message; }
    int hostBatteryPercent() const { return m_hostBattery; }
    bool hostBatteryValid() const { return m_hostBattery >= 0; }
    void setHostBattery(int percent);

    // 用配对文件里的四要素起通道：host、port、证书指纹（hex 或原始 32 字节）、token。
    // 指纹不是 64 hex 时直接拒绝启动——空指纹等于不校验，必须失败关闭。
    void start(const QString &host, quint16 port, const QString &pinHex, const QString &token);
    bool running() const { return m_running; }

    Q_INVOKABLE void setEnabled(bool enabled);
    Q_INVOKABLE void setRecording(bool enabled);
    // Trusted host integration only: invoke on terminal authentication changes.
    Q_INVOKABLE void setAuthenticatedUser(const QString &opaqueUserKey);
    Q_INVOKABLE void setPlacement(const QString &name, double x, double y, double angle, double length);
    Q_INVOKABLE void demoToggleBeam();
    Q_INVOKABLE void demoTogglePogo();
signals:
    void changed();
    void placementChanged();
private:
    void pollStatus();
    void send(const QVariantMap &command);
    void handleReply(const QByteArray &body, const QString &error);
    void useDeviceLayout(const QString &id);
    void setMessage(const QString &text);

    HttpDeviceClient *m_client = nullptr;
    QTimer m_poll;      // 1 s 轮询 status
    QTimer m_stale;     // 4.5 s 没数据 -> offline
    QSettings m_settings;
    QVariantMap m_data, m_placement;
    QString m_host, m_token, m_message, m_device;
    QByteArray m_pin;
    quint16 m_port = 0;
    bool m_demo = false, m_online = false, m_busy = false, m_authenticated = false;
    bool m_running = false;
    int m_hostBattery = -1;
};
