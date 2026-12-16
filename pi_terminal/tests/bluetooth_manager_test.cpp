// BlueZ 后端纯逻辑与设置分类契约。
//
// 不依赖系统 BlueZ / 系统总线：
//   - BlueZModel / 地址归一化 / profile 名称 / 错误文案 都是纯函数或内存模型；
//   - ensurePaired 的降级路径用无效地址验证“只回调一次、给中文原因、主线程”；
//   - 设置分类的 key 顺序直接读 QML 源码，防止再写死下标漏掉 bluetooth。

#include <QtTest>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

#include "bluetooth/BlueZModel.h"
#include "bluetooth/BluetoothManager.h"

namespace {

QVariantMap adapterProps(bool powered, bool discovering = false)
{
    return {
        {QStringLiteral("Address"), QStringLiteral("AA:BB:CC:DD:EE:01")},
        {QStringLiteral("Name"), QStringLiteral("hci0")},
        {QStringLiteral("Alias"), QStringLiteral("pi-adapter")},
        {QStringLiteral("Powered"), powered},
        {QStringLiteral("Discovering"), discovering},
    };
}

QVariantMap deviceProps(const QString &address, bool paired, bool connected,
                        const QStringList &uuids = {})
{
    return {
        {QStringLiteral("Address"), address},
        {QStringLiteral("Name"), QStringLiteral("Device ") + address.right(2)},
        {QStringLiteral("Alias"), QStringLiteral("Alias ") + address.right(2)},
        {QStringLiteral("Paired"), paired},
        {QStringLiteral("Connected"), connected},
        {QStringLiteral("UUIDs"), uuids},
    };
}

class BluetoothManagerTest : public QObject {
    Q_OBJECT
private slots:
    void addressNormalization()
    {
        QCOMPARE(normalizeBluetoothAddress(QStringLiteral("AA:BB:CC:DD:EE:FF")),
                 QStringLiteral("aa:bb:cc:dd:ee:ff"));
        QCOMPARE(normalizeBluetoothAddress(QStringLiteral(" aa-bb-cc-dd-ee-ff ")),
                 QStringLiteral("aa:bb:cc:dd:ee:ff"));
        QCOMPARE(normalizeBluetoothAddress(QStringLiteral("aabbccddeeff")),
                 QStringLiteral("aa:bb:cc:dd:ee:ff"));
        QVERIFY(normalizeBluetoothAddress(QStringLiteral("aa:bb:cc:dd:ee")).isEmpty());
        QVERIFY(normalizeBluetoothAddress(QStringLiteral("zz:bb:cc:dd:ee:ff")).isEmpty());
        QVERIFY(isValidBluetoothAddress(QStringLiteral("aa:bb:cc:dd:ee:ff")));
        QVERIFY(!isValidBluetoothAddress(QStringLiteral("AA:BB:CC:DD:EE:FF")));
        QVERIFY(bluetoothAddressFromDevicePath(
                    QStringLiteral("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"))
                == QStringLiteral("aa:bb:cc:dd:ee:ff"));
        QVERIFY(bluetoothAddressFromDevicePath(QStringLiteral("/org/bluez/hci0")).isEmpty());
    }

    void moduleAddressListNormalization()
    {
        const QStringList normalized = normalizeBluetoothAddressList({
            QStringLiteral("AA:BB:CC:DD:EE:FF"),
            QStringLiteral("aa-bb-cc-dd-ee-ff"),
            QStringLiteral("bad"),
            QStringLiteral("11:22:33:44:55:66"),
        });
        QCOMPARE(normalized.size(), 2);
        QCOMPARE(normalized.at(0), QStringLiteral("aa:bb:cc:dd:ee:ff"));
        QVERIFY(bluetoothAddressInList(QStringLiteral("AA:BB:CC:DD:EE:FF"), normalized));
        QVERIFY(!bluetoothAddressInList(QStringLiteral("11:22:33:44:55:77"), normalized));
    }

    void profileNameMapping()
    {
        QCOMPARE(bluetoothProfileName(QStringLiteral("0000110b-0000-1000-8000-00805f9b34fb")),
                 QStringLiteral("音频接收端（A2DP）"));
        QCOMPARE(bluetoothProfileName(QStringLiteral("0000110B-0000-1000-8000-00805F9B34FB")),
                 QStringLiteral("音频接收端（A2DP）"));
        QCOMPARE(bluetoothProfileName(QStringLiteral("1101")), QStringLiteral("串口（SPP）"));
        QCOMPARE(bluetoothProfileName(QStringLiteral("00001124-0000-1000-8000-00805f9b34fb")),
                 QStringLiteral("人机接口设备（HID）"));
        QVERIFY(bluetoothProfileName(QStringLiteral("12345678-1234-1234-1234-1234567890ab")).isEmpty());
        QVERIFY(bluetoothProfileName(QStringLiteral("not-a-uuid")).isEmpty());
        QVERIFY(bluetoothProfileName(QString()).isEmpty());
    }

    void errorTextMapping()
    {
        QCOMPARE(bluetoothErrorText(QStringLiteral("org.freedesktop.DBus.Error.AccessDenied"),
                                    QString(), QStringLiteral("fallback")),
                 QStringLiteral("权限不足：当前用户无权执行该蓝牙操作"));
        QCOMPARE(bluetoothErrorText(QStringLiteral("org.bluez.Error.AuthenticationCanceled"),
                                    QString(), QStringLiteral("fallback")),
                 QStringLiteral("配对已取消"));
        QCOMPARE(bluetoothErrorText(QStringLiteral("org.bluez.Error.Failed"),
                                    QStringLiteral("No agent available"),
                                    QStringLiteral("fallback")),
                 QStringLiteral("配对助手不可用"));
        QCOMPARE(bluetoothErrorText(QStringLiteral("org.freedesktop.DBus.Error.ServiceUnknown"),
                                    QString(), QStringLiteral("fallback")),
                 QStringLiteral("BlueZ 服务不可用"));
        QCOMPARE(bluetoothErrorText(QStringLiteral("com.example.Unknown"), QString(),
                                    QStringLiteral("兜底")),
                 QStringLiteral("兜底"));
    }

    void modelManagedObjectsAndSignals()
    {
        BlueZModel model;
        QVariantMap objects;
        objects.insert(QStringLiteral("/org/bluez/hci0"),
                       QVariantMap{{QStringLiteral("org.bluez.Adapter1"), adapterProps(true)}});
        objects.insert(QStringLiteral("/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"),
                       QVariantMap{{QStringLiteral("org.bluez.Device1"),
                                    deviceProps(QStringLiteral("AA:BB:CC:DD:EE:FF"), true, true,
                                                {QStringLiteral("0000110b-0000-1000-8000-00805f9b34fb")})}});
        model.applyManagedObjects(objects);

        QCOMPARE(model.adapters().size(), 1);
        QCOMPARE(model.adapters().first().displayName(), QStringLiteral("pi-adapter"));
        QVERIFY(model.anyAdapterPowered());
        QCOMPARE(model.devices().size(), 1);
        const BlueZDevice device = model.devices().first();
        QCOMPARE(device.address, QStringLiteral("aa:bb:cc:dd:ee:ff"));
        QVERIFY(device.paired);
        QVERIFY(device.connected);
        QVERIFY(model.isPaired(QStringLiteral("AA:BB:CC:DD:EE:FF")));
        QCOMPARE(model.adapterPathForDevice(QStringLiteral("aa:bb:cc:dd:ee:ff")),
                 QStringLiteral("/org/bluez/hci0"));

        // InterfacesAdded：新设备进来；PropertiesChanged：配对状态变化。
        model.applyInterfacesAdded(
            QStringLiteral("/org/bluez/hci0/dev_11_22_33_44_55_66"),
            QVariantMap{{QStringLiteral("org.bluez.Device1"),
                         deviceProps(QStringLiteral("11:22:33:44:55:66"), false, false)}});
        QCOMPARE(model.devices().size(), 2);
        QVERIFY(!model.isPaired(QStringLiteral("11:22:33:44:55:66")));
        model.applyPropertiesChanged(
            QStringLiteral("/org/bluez/hci0/dev_11_22_33_44_55_66"),
            QStringLiteral("org.bluez.Device1"),
            QVariantMap{{QStringLiteral("Paired"), true}}, {});
        QVERIFY(model.isPaired(QStringLiteral("11:22:33:44:55:66")));

        // InterfacesRemoved 设备；拔掉适配器时其下设备一起消失。
        model.applyInterfacesRemoved(
            QStringLiteral("/org/bluez/hci0/dev_11_22_33_44_55_66"),
            {QStringLiteral("org.bluez.Device1")});
        QCOMPARE(model.devices().size(), 1);
        model.applyInterfacesRemoved(QStringLiteral("/org/bluez/hci0"),
                                     {QStringLiteral("org.bluez.Adapter1")});
        QVERIFY(model.adapters().isEmpty());
        QVERIFY(model.devices().isEmpty());
    }

    void ensurePairedRejectsInvalidAddressOnce()
    {
        BluetoothManager &manager = BluetoothManager::instance();
        QVERIFY(!manager.isPaired(QStringLiteral("not-an-address")));

        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        int calls = 0;
        bool success = true;
        QString error;
        QThread *callbackThread = nullptr;
        manager.ensurePaired(QStringLiteral("not-an-address"),
                             [&](bool ok, const QString &message) {
            ++calls;
            success = ok;
            error = message;
            callbackThread = QThread::currentThread();
            loop.quit();
        });
        timer.start(2000);
        loop.exec();
        QCOMPARE(calls, 1);
        QVERIFY(!success);
        QVERIFY(!error.isEmpty());
        QCOMPARE(callbackThread, QCoreApplication::instance()->thread());
        // 再等一小会儿，确认不会重复回调。
        QTest::qWait(50);
        QCOMPARE(calls, 1);
    }

    void moduleAddressFiltering()
    {
        BluetoothManager &manager = BluetoothManager::instance();
        manager.setModuleAddresses({QStringLiteral("AA:BB:CC:DD:EE:FF")});
        QCOMPARE(manager.moduleAddresses(), QStringList{QStringLiteral("aa:bb:cc:dd:ee:ff")});
        QVERIFY(manager.isModuleAddress(QStringLiteral("aa-bb-cc-dd-ee-ff")));
        QVERIFY(!manager.isModuleAddress(QStringLiteral("11:22:33:44:55:66")));

        // 动作层过滤：即使 BlueZ 不可用，模块地址也先被“设备与模块”页边界拦下，
        // 不会落到 pairDevice 的 BlueZ 调用。
        QSignalSpy notices(&manager, SIGNAL(notice(QString)));
        manager.pairDevice(QStringLiteral("AA:BB:CC:DD:EE:FF"));
        QCOMPARE(notices.count(), 1);
        QVERIFY(notices.first().first().toString().contains(QStringLiteral("模块蓝牙地址")));
        notices.clear();
        manager.forgetDevice(QStringLiteral("aa-bb-cc-dd-ee-ff"));
        QCOMPARE(notices.count(), 1);
        QVERIFY(notices.first().first().toString().contains(QStringLiteral("模块蓝牙地址")));

        manager.setModuleAddresses({});
        QVERIFY(!manager.isModuleAddress(QStringLiteral("aa:bb:cc:dd:ee:ff")));
    }

    void settingsCategoryKeysAndHardcodedIndexes()
    {
        const QString qmlDir = QString::fromUtf8(ORANGE_PI_QML_SOURCE_DIR);
        QFile mainFile(qmlDir + QStringLiteral("/Main.qml"));
        QVERIFY2(mainFile.open(QIODevice::ReadOnly), qPrintable(mainFile.fileName()));
        const QString mainText = QString::fromUtf8(mainFile.readAll());
        QFile settingsFile(qmlDir + QStringLiteral("/SettingsPage.qml"));
        QVERIFY2(settingsFile.open(QIODevice::ReadOnly), qPrintable(settingsFile.fileName()));
        const QString settingsText = QString::fromUtf8(settingsFile.readAll());

        const QRegularExpression keysRe(
            QStringLiteral("settingsCategoryKeys\\s*:\\s*\\[(.*?)\\]"),
            QRegularExpression::DotMatchesEverythingOption);
        const QRegularExpressionMatch keysMatch = keysRe.match(mainText);
        QVERIFY2(keysMatch.hasMatch(), "Main.qml 里找不到 settingsCategoryKeys");
        QStringList keys;
        const QRegularExpression quoted(QStringLiteral("\"([a-z]+)\""));
        auto it = quoted.globalMatch(keysMatch.captured(1));
        while (it.hasNext()) keys.append(it.next().captured(1));

        const QRegularExpression categoriesRe(
            QStringLiteral("defaultCategories:\\s*\\[(.*?)\\n    \\]"),
            QRegularExpression::DotMatchesEverythingOption);
        const QRegularExpressionMatch categoriesMatch = categoriesRe.match(settingsText);
        QVERIFY2(categoriesMatch.hasMatch(), "SettingsPage.qml 里找不到 defaultCategories");
        QStringList categoryKeys;
        const QRegularExpression keyRe(QStringLiteral("key\\s*:\\s*\"([a-z]+)\""));
        auto categoriesIt = keyRe.globalMatch(categoriesMatch.captured(1));
        while (categoriesIt.hasNext()) categoryKeys.append(categoriesIt.next().captured(1));

        QCOMPARE(keys.size(), 16);
        QCOMPARE(categoryKeys, keys);
        const int network = keys.indexOf(QStringLiteral("network"));
        const int bluetooth = keys.indexOf(QStringLiteral("bluetooth"));
        const int display = keys.indexOf(QStringLiteral("display"));
        QVERIFY(network >= 0);
        QCOMPARE(bluetooth, network + 1);
        QVERIFY(display > bluetooth);

        // 提示文案/短标题必须跟着分类一起存在。
        QVERIFY(categoriesMatch.captured(1).contains(QStringLiteral("蓝牙连接")));
        QVERIFY(categoriesMatch.captured(1).contains(QStringLiteral("shortTitle:I18n.t(\"蓝牙\")")));
        QVERIFY(QRegularExpression(QStringLiteral("networkSettingsPage\\s*,\\s*bluetoothSettingsPage"))
                    .match(mainText).hasMatch());

        // 不许再写死分类下标；跳转/激活判断都用 settingsCategoryIndex("key")。
        const QRegularExpression hardcoded[] = {
            QRegularExpression(QStringLiteral("settingsCategory\\s*===\\s*[0-9]+")),
            QRegularExpression(QStringLiteral("settingsCategory\\s*=\\s*[0-9]+")),
            QRegularExpression(QStringLiteral("openSettingsCategory\\(\\s*[0-9]+")),
        };
        for (const QRegularExpression &re : hardcoded)
            QVERIFY2(!re.match(mainText).hasMatch(),
                     qPrintable(QStringLiteral("Main.qml 仍有写死的分类下标：") + re.pattern()));
    }
};

} // namespace

QTEST_GUILESS_MAIN(BluetoothManagerTest)
#include "bluetooth_manager_test.moc"
