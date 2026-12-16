// 蓝牙设置页 QML 回归（fake bluetoothManager，不依赖 BlueZ/系统总线）。
//
// 覆盖：不可用态、模块地址在页内被过滤、设备列表/配对动作、profile 行、
// 配对码/确认对话框（含 PIN 输入）、忘记设备行内二次确认、扫描与适配器开关。

#include <QtTest>
#include <QColor>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QScopedPointer>
#include <QUrl>

#include <memory>

#include "ui/TerminalUi.h"

namespace {

class StubSystemTools : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString uiLanguage READ uiLanguage CONSTANT)
public:
    QString uiLanguage() const { return QStringLiteral("zh"); }
    Q_INVOKABLE QString settingsRead(const QString &, const QString &fallback) const
    {
        return fallback;
    }
    Q_INVOKABLE bool settingsWrite(const QString &, const QString &) { return true; }
    Q_INVOKABLE QUrl monochromeIcon(const QString &, bool) const { return {}; }
    Q_INVOKABLE QUrl tintedIcon(const QString &, const QColor &) const { return {}; }
};

class FakeBluetooth : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(QString unavailableReason READ unavailableReason NOTIFY stateChanged)
    Q_PROPERTY(bool powered READ powered NOTIFY stateChanged)
    Q_PROPERTY(QVariantList adapters READ adapters NOTIFY stateChanged)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY stateChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY stateChanged)
    Q_PROPERTY(QString pairingCode READ pairingCode NOTIFY pairingChanged)
    Q_PROPERTY(QString pairingHint READ pairingHint NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingConfirmPending READ pairingConfirmPending NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingInputPending READ pairingInputPending NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingInputNumeric READ pairingInputNumeric NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingBusy READ pairingBusy NOTIFY pairingChanged)
    Q_PROPERTY(QString pairingDevice READ pairingDevice NOTIFY pairingChanged)
    Q_PROPERTY(bool pairingAgentAvailable READ pairingAgentAvailable NOTIFY stateChanged)
    Q_PROPERTY(QString pairingAgentReason READ pairingAgentReason NOTIFY stateChanged)
    Q_PROPERTY(QStringList moduleAddresses READ moduleAddresses NOTIFY stateChanged)

public:
    FakeBluetooth()
    {
        unavailableReason_ = QString();
        adapters_ = {
            QVariantMap{{QStringLiteral("path"), QStringLiteral("/org/bluez/hci0")},
                        {QStringLiteral("address"), QStringLiteral("aa:bb:cc:dd:ee:01")},
                        {QStringLiteral("name"), QStringLiteral("pi-adapter")},
                        {QStringLiteral("powered"), true},
                        {QStringLiteral("discovering"), false}},
        };
        devices_ = {
            QVariantMap{{QStringLiteral("address"), QStringLiteral("11:22:33:44:55:66")},
                        {QStringLiteral("name"), QStringLiteral("耳机")},
                        {QStringLiteral("paired"), true},
                        {QStringLiteral("connected"), false},
                        {QStringLiteral("profiles"),
                         QVariantList{
                             QVariantMap{{QStringLiteral("uuid"), QStringLiteral("0000110b-0000-1000-8000-00805f9b34fb")},
                                         {QStringLiteral("name"), QStringLiteral("音频接收端（A2DP）")}},
                             QVariantMap{{QStringLiteral("uuid"), QStringLiteral("12345678-1234-1234-1234-1234567890ab")},
                                         {QStringLiteral("name"), QString()}},
                         }}},
            QVariantMap{{QStringLiteral("address"), QStringLiteral("22:33:44:55:66:77")},
                        {QStringLiteral("name"), QStringLiteral("音箱")},
                        {QStringLiteral("paired"), false},
                        {QStringLiteral("connected"), false},
                        {QStringLiteral("profiles"), QVariantList{}}},
            // 宿主没来得及注入、或后端过滤失手时，页面仍必须挡住它。
            QVariantMap{{QStringLiteral("address"), QStringLiteral("aa:bb:cc:dd:ee:ff")},
                        {QStringLiteral("name"), QStringLiteral("模块")},
                        {QStringLiteral("paired"), false},
                        {QStringLiteral("connected"), false},
                        {QStringLiteral("profiles"), QVariantList{}}},
        };
        moduleAddresses_ = {QStringLiteral("aa:bb:cc:dd:ee:ff")};
    }

    bool available() const { return available_; }
    QString unavailableReason() const { return unavailableReason_; }
    bool powered() const { return powered_; }
    QVariantList adapters() const { return adapters_; }
    QVariantList devices() const { return devices_; }
    bool scanning() const { return scanning_; }
    QString pairingCode() const { return pairingCode_; }
    QString pairingHint() const { return pairingHint_; }
    bool pairingConfirmPending() const { return pairingConfirm_; }
    bool pairingInputPending() const { return pairingInput_; }
    bool pairingInputNumeric() const { return pairingInputNumeric_; }
    bool pairingBusy() const { return pairingBusy_; }
    QString pairingDevice() const { return pairingDevice_; }
    bool pairingAgentAvailable() const { return pairingAgentAvailable_; }
    QString pairingAgentReason() const { return pairingAgentReason_; }
    QStringList moduleAddresses() const { return moduleAddresses_; }

    Q_INVOKABLE void refresh() { ++refreshCalls; }
    Q_INVOKABLE void startScan() { ++startScanCalls; }
    Q_INVOKABLE void stopScan() { ++stopScanCalls; }
    Q_INVOKABLE void setAdapterPowered(const QString &path, bool powered)
    {
        poweredPath = path;
        poweredValue = powered;
        ++setPowerCalls;
    }
    Q_INVOKABLE void pairDevice(const QString &address)
    {
        ++pairCalls;
        lastPairAddress = address;
    }
    Q_INVOKABLE void confirmPairing(bool accept)
    {
        ++confirmCalls;
        lastConfirm = accept;
    }
    Q_INVOKABLE void submitPairingCode(const QString &code)
    {
        ++submitCalls;
        lastCode = code;
    }
    Q_INVOKABLE void cancelPairing() { ++cancelCalls; }
    Q_INVOKABLE void forgetDevice(const QString &address)
    {
        ++forgetCalls;
        lastForgetAddress = address;
    }
    Q_INVOKABLE void connectProfile(const QString &address, const QString &uuid)
    {
        ++connectCalls;
        lastProfileAddress = address;
        lastProfileUuid = uuid;
    }
    Q_INVOKABLE void disconnectProfile(const QString &address, const QString &uuid)
    {
        ++disconnectCalls;
        lastProfileAddress = address;
        lastProfileUuid = uuid;
    }
    Q_INVOKABLE QString profileName(const QString &) const { return {}; }
    Q_INVOKABLE bool isModuleAddress(const QString &address) const
    {
        return moduleAddresses_.contains(address.trimmed().toLower());
    }

    // 测试侧状态控制
    void setAvailable(bool value, const QString &reason = QString())
    {
        available_ = value;
        unavailableReason_ = reason;
        emit stateChanged();
    }
    void setScanning(bool value)
    {
        scanning_ = value;
        emit stateChanged();
    }
    void setPairingConfirm(bool busy, const QString &device, const QString &code,
                           const QString &hint)
    {
        pairingBusy_ = busy;
        pairingDevice_ = device;
        pairingCode_ = code;
        pairingHint_ = hint;
        pairingConfirm_ = true;
        pairingInput_ = false;
        pairingInputNumeric_ = false;
        emit pairingChanged();
    }
    void setPairingInput(bool busy, const QString &device, bool numeric,
                         const QString &hint)
    {
        pairingBusy_ = busy;
        pairingDevice_ = device;
        pairingCode_ = QString();
        pairingHint_ = hint;
        pairingConfirm_ = false;
        pairingInput_ = true;
        pairingInputNumeric_ = numeric;
        emit pairingChanged();
    }
    void clearPairing()
    {
        pairingBusy_ = false;
        pairingDevice_ = QString();
        pairingCode_ = QString();
        pairingHint_ = QString();
        pairingConfirm_ = false;
        pairingInput_ = false;
        pairingInputNumeric_ = false;
        emit pairingChanged();
    }

    int refreshCalls = 0;
    int startScanCalls = 0;
    int stopScanCalls = 0;
    int setPowerCalls = 0;
    int pairCalls = 0;
    int confirmCalls = 0;
    int submitCalls = 0;
    int cancelCalls = 0;
    int forgetCalls = 0;
    int connectCalls = 0;
    int disconnectCalls = 0;
    QString poweredPath;
    bool poweredValue = true;
    QString lastPairAddress;
    bool lastConfirm = false;
    QString lastCode;
    QString lastForgetAddress;
    QString lastProfileAddress;
    QString lastProfileUuid;

signals:
    void stateChanged();
    void pairingChanged();
    void notice(const QString &message);

private:
    bool available_ = true;
    QString unavailableReason_;
    bool powered_ = true;
    QVariantList adapters_;
    QVariantList devices_;
    bool scanning_ = false;
    QString pairingCode_;
    QString pairingHint_;
    bool pairingConfirm_ = false;
    bool pairingInput_ = false;
    bool pairingInputNumeric_ = false;
    bool pairingBusy_ = false;
    QString pairingDevice_;
    bool pairingAgentAvailable_ = true;
    QString pairingAgentReason_;
    QStringList moduleAddresses_;
};

QQuickItem *findItem(QQuickItem *root, const QString &name)
{
    if (!root) return nullptr;
    for (QQuickItem *child : root->childItems()) {
        if (QQuickItem *found = findItem(child, name)) return found;
    }
    if (root->objectName() == name) return root;
    return nullptr;
}

// Popup 的 contentItem 由 Overlay 接管，不一定在页面 childItems 树里；两种
// 查找都试一遍。
QObject *findAny(QObject *root, const QString &name)
{
    if (!root) return nullptr;
    if (QQuickItem *item = qobject_cast<QQuickItem *>(root)) {
        if (QQuickItem *found = findItem(item, name)) return found;
    }
    if (root->objectName() == name) return root;
    return root->findChild<QObject *>(name);
}

void collectTexts(QQuickItem *root, QStringList *out)
{
    if (!root || !root->isVisible()) return;
    const QVariant text = root->property("text");
    if (text.isValid() && text.metaType().id() == QMetaType::QString) {
        const QString value = text.toString().trimmed();
        if (!value.isEmpty()) out->append(value);
    }
    for (QQuickItem *child : root->childItems())
        collectTexts(child, out);
}

} // namespace

class BluetoothSettingsQmlTest : public QObject {
    Q_OBJECT
private:
    QScopedPointer<QQmlEngine> engine_;
    QScopedPointer<StubSystemTools> tools_;

    struct Page {
        std::unique_ptr<QObject> object;
        QQuickItem *root = nullptr;
        std::unique_ptr<QQuickWindow> window;
    };

    std::unique_ptr<Page> loadPage(FakeBluetooth *bluetooth)
    {
        auto page = std::make_unique<Page>();
        QQmlComponent component(engine_.data(),
            QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/BluetoothSettingsPage.qml")));
        if (!component.isReady()) {
            qWarning().noquote() << "BluetoothSettingsPage.qml:" << component.errorString();
            return nullptr;
        }
        engine_->rootContext()->setContextProperty(QStringLiteral("bluetoothManager"), bluetooth);
        engine_->rootContext()->setContextProperty(QStringLiteral("systemTools"), tools_.data());
        page->object.reset(component.create());
        if (!page->object) {
            qWarning().noquote() << "BluetoothSettingsPage.qml create:" << component.errorString();
            return nullptr;
        }
        page->root = qobject_cast<QQuickItem *>(page->object.get());
        if (!page->root) return nullptr;
        page->window = std::make_unique<QQuickWindow>();
        page->window->resize(900, 900);
        page->root->setParentItem(page->window->contentItem());
        page->root->setWidth(900);
        page->root->setHeight(900);
        page->window->show();
        QTest::qWait(250);
        return page;
    }

private slots:
    void initTestCase()
    {
        QQuickStyle::setStyle(QStringLiteral("Material"));
        initializeTerminalUi();
        engine_.reset(new QQmlEngine());
        engine_->addImportPath(QStringLiteral("qrc:/qt/qml"));
        tools_.reset(new StubSystemTools());
    }

    void unavailableStateShowsReason()
    {
        FakeBluetooth bluetooth;
        bluetooth.setAvailable(false,
            QStringLiteral("BlueZ 服务不可用（未安装或未启动 bluetoothd）"));
        auto page = loadPage(&bluetooth);
        QVERIFY(page);
        QQuickItem *root = page->root;
        QCOMPARE(root->property("available").toBool(), false);
        QQuickItem *hint = findItem(root, QStringLiteral("bluetoothUnavailableHint"));
        QVERIFY2(hint, "unavailable hint missing");
        QTRY_VERIFY(hint->isVisible());
        QVERIFY(hint->property("text").toString().contains(QStringLiteral("BlueZ 服务不可用")));
        QQuickItem *section = findItem(root, QStringLiteral("bluetoothDeviceSection"));
        if (section) QVERIFY(!section->isVisible());
    }

    void deviceListFiltersModulesAndPairs()
    {
        FakeBluetooth bluetooth;
        auto page = loadPage(&bluetooth);
        QVERIFY(page);
        QQuickItem *root = page->root;
        QCOMPARE(root->property("visibleDevices").toList().size(), 2);
        QVERIFY(findItem(root, QStringLiteral("bluetoothDeviceRow_11:22:33:44:55:66")));
        QVERIFY(findItem(root, QStringLiteral("bluetoothDeviceRow_22:33:44:55:66:77")));
        QVERIFY(!findItem(root, QStringLiteral("bluetoothDeviceRow_aa:bb:cc:dd:ee:ff")));

        // 配对未配对设备。
        QVERIFY(QMetaObject::invokeMethod(root, "pairDevice",
                                          Q_ARG(QVariant, QStringLiteral("22:33:44:55:66:77"))));
        QCOMPARE(bluetooth.pairCalls, 1);
        QCOMPARE(bluetooth.lastPairAddress, QStringLiteral("22:33:44:55:66:77"));

        // 模块地址：页面动作层拦下，不能落到 pairDevice。
        QVERIFY(QMetaObject::invokeMethod(root, "pairDevice",
                                          Q_ARG(QVariant, QStringLiteral("aa:bb:cc:dd:ee:ff"))));
        QCOMPARE(bluetooth.pairCalls, 1);
        QVERIFY(root->property("message").toString().contains(QStringLiteral("模块")));

        // 扩展 profile：已知 profile 显示中文名，未知 UUID 原样显示。
        QVERIFY(QMetaObject::invokeMethod(root, "toggleProfiles",
                                          Q_ARG(QVariant, QStringLiteral("11:22:33:44:55:66"))));
        QTest::qWait(150);
        QStringList texts;
        collectTexts(root, &texts);
        const QString joined = texts.join(QStringLiteral(" | "));
        QVERIFY2(joined.contains(QStringLiteral("音频接收端（A2DP）")), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("12345678-1234-1234-1234-1234567890ab")),
                 qPrintable(joined));
        QVERIFY(findAny(root, QStringLiteral("bluetoothProfileConnect")));
        QVERIFY(QMetaObject::invokeMethod(root, "connectProfile",
                                          Q_ARG(QVariant, QStringLiteral("11:22:33:44:55:66")),
                                          Q_ARG(QVariant, QStringLiteral("0000110b-0000-1000-8000-00805f9b34fb"))));
        QCOMPARE(bluetooth.connectCalls, 1);
        QCOMPARE(bluetooth.lastProfileUuid,
                 QStringLiteral("0000110b-0000-1000-8000-00805f9b34fb"));
        QVERIFY(QMetaObject::invokeMethod(root, "disconnectProfile",
                                          Q_ARG(QVariant, QStringLiteral("11:22:33:44:55:66")),
                                          Q_ARG(QVariant, QStringLiteral("12345678-1234-1234-1234-1234567890ab"))));
        QCOMPARE(bluetooth.disconnectCalls, 1);
    }

    void pairingDialogsAndInput()
    {
        FakeBluetooth bluetooth;
        bluetooth.setPairingConfirm(true, QStringLiteral("11:22:33:44:55:66"),
                                    QStringLiteral("123456"),
                                    QStringLiteral("请确认另一台设备显示的配对码相同"));
        auto page = loadPage(&bluetooth);
        QVERIFY(page);
        QQuickItem *root = page->root;
        QTRY_VERIFY(root->property("pairingDialogVisible").toBool());
        QObject *popup = root->findChild<QObject *>(QStringLiteral("bluetoothPairingDialog"));
        QVERIFY2(popup, "pairing dialog missing");
        QTRY_VERIFY(popup->property("opened").toBool());
        QObject *code = findAny(root, QStringLiteral("bluetoothPairingCode"));
        QVERIFY2(code, "pairing code text missing");
        QVERIFY(code->property("visible").toBool());
        QCOMPARE(code->property("text").toString(), QStringLiteral("123 456"));
        QVERIFY(findAny(root, QStringLiteral("bluetoothPairingConfirm")));
        QVERIFY(QMetaObject::invokeMethod(root, "submitPairing"));
        QCOMPARE(bluetooth.confirmCalls, 1);
        QCOMPARE(bluetooth.lastConfirm, true);

        // RequestPinCode / RequestPasskey：输入框出现，提交配对码。
        bluetooth.clearPairing();
        bluetooth.setPairingInput(true, QStringLiteral("22:33:44:55:66:77"), true,
                                  QStringLiteral("请输入另一台设备上显示的 6 位配对码"));
        QTest::qWait(100);
        QTRY_VERIFY(findAny(root, QStringLiteral("bluetoothPairingCodeField")));
        QObject *field = findAny(root, QStringLiteral("bluetoothPairingCodeField"));
        QVERIFY2(field, "pairing code field missing");
        field->setProperty("text", QStringLiteral("654321"));
        QVERIFY(QMetaObject::invokeMethod(root, "submitPairing"));
        QCOMPARE(bluetooth.submitCalls, 1);
        QCOMPARE(bluetooth.lastCode, QStringLiteral("654321"));

        // 取消配对走 cancelPairing。
        QVERIFY(QMetaObject::invokeMethod(root, "cancelPairing"));
        QCOMPARE(bluetooth.cancelCalls, 1);
    }

    void forgetUsesInlineConfirmation()
    {
        FakeBluetooth bluetooth;
        auto page = loadPage(&bluetooth);
        QVERIFY(page);
        QQuickItem *root = page->root;
        QVERIFY(QMetaObject::invokeMethod(root, "requestForget",
                                          Q_ARG(QVariant, QStringLiteral("11:22:33:44:55:66"))));
        QCOMPARE(root->property("pendingForgetAddress").toString(),
                 QStringLiteral("11:22:33:44:55:66"));
        QObject *confirm = findAny(root, QStringLiteral("bluetoothForgetConfirm"));
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(root, "confirmForget",
                                          Q_ARG(QVariant, QStringLiteral("11:22:33:44:55:66"))));
        QCOMPARE(bluetooth.forgetCalls, 1);
        QCOMPARE(bluetooth.lastForgetAddress, QStringLiteral("11:22:33:44:55:66"));
        QCOMPARE(root->property("pendingForgetAddress").toString(), QString());
    }

    void scanAndPowerActions()
    {
        FakeBluetooth bluetooth;
        auto page = loadPage(&bluetooth);
        QVERIFY(page);
        QQuickItem *root = page->root;
        QVERIFY(QMetaObject::invokeMethod(root, "toggleScan"));
        QCOMPARE(bluetooth.startScanCalls, 1);
        bluetooth.setScanning(true);
        QTest::qWait(100);
        QVERIFY(QMetaObject::invokeMethod(root, "toggleScan"));
        QCOMPARE(bluetooth.stopScanCalls, 1);

        QVERIFY(QMetaObject::invokeMethod(root, "setAdapterPowered",
                                          Q_ARG(QVariant, QStringLiteral("/org/bluez/hci0")),
                                          Q_ARG(QVariant, false)));
        QCOMPARE(bluetooth.setPowerCalls, 1);
        QCOMPARE(bluetooth.poweredPath, QStringLiteral("/org/bluez/hci0"));
        QCOMPARE(bluetooth.poweredValue, false);
    }

    // 不注入 bluetoothManager context property 时，页面必须能通过
    // Terminal.Native.BluetoothLink 单例拿到后端（真机走的就是这条路径）。
    // 没有 BlueZ 的机器会落到不可用态；有 BlueZ 的机器也至少要正常渲染。
    void nativeSingletonFallbackLoads()
    {
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral("qrc:/qt/qml"));
        engine.rootContext()->setContextProperty(QStringLiteral("systemTools"), tools_.data());
        QQmlComponent component(&engine,
            QUrl(QStringLiteral("qrc:/qt/qml/OrangePiTerminal/BluetoothSettingsPage.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(root);
        QQuickWindow window;
        window.resize(800, 600);
        root->setParentItem(window.contentItem());
        root->setWidth(800);
        root->setHeight(600);
        window.show();
        QTest::qWait(250);
        QVERIFY2(root->property("bt").value<QObject *>() != nullptr,
                 "BluetoothLink singleton fallback did not resolve");
        QCOMPARE(root->property("pairingDialogVisible").toBool(), false);
    }
};

QTEST_MAIN(BluetoothSettingsQmlTest)
#include "bluetooth_settings_qml_test.moc"
