#include "TerminalUi.h"
#include "BlurItem.h"
#include "TextFormatter.h"
#include "PetSpriteItem.h"
#include "PetLibrary.h"
#include "GstVideoItem.h"
#include "VlcVideoItem.h"
#include "bluetooth/BluetoothManager.h"
#include <QtQml/qqml.h>
#include <QtQml/QQmlEngine>
#include <mutex>

void initializeTerminalUi() {
    static std::once_flag initialized;
    std::call_once(initialized, [] {
        qmlRegisterType<BlurItem>("Terminal.Native", 1, 0, "BlurItem");
        qmlRegisterType<TextFormatter>("Terminal.Native", 1, 0, "TextFormatter");
        qmlRegisterType<PetSpriteItem>("Terminal.Native", 1, 0, "PetSpriteItem");
        qmlRegisterType<PetLibrary>("Terminal.Native", 1, 0, "PetLibrary");
        qmlRegisterType<GstVideoItem>("Terminal.Native", 1, 0, "GstVideoItem");
        qmlRegisterType<VlcVideoItem>("Terminal.Native", 1, 0, "VlcVideoItem");
        // 蓝牙设置页与传输层共用同一个 BluetoothManager 单例。QML 侧注册成
        // Terminal.Native.BluetoothLink，页面在宿主未注入 bluetoothManager 时
        // 也能工作；宿主若另设 context property 则优先使用宿主注入的实例。
        qmlRegisterSingletonType<BluetoothManager>(
            "Terminal.Native", 1, 0, "BluetoothLink",
            [](QQmlEngine *, QJSEngine *) -> QObject * {
                BluetoothManager *manager = &BluetoothManager::instance();
                QQmlEngine::setObjectOwnership(manager, QQmlEngine::CppOwnership);
                return manager;
            });
    });
}
