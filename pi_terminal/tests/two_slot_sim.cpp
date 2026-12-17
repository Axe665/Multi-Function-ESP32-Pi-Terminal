// 双槽可行性模拟（临时验证程序，不参与产品构建）。
//
// 目的：在硬件落实第二个模块插槽之前，验证端侧能否同时容纳两个模块：
//   1. 两条 attach 分别落在 slot 0 / slot 1，都通过槽位路由；
//   2. 两个会话同时存在，cards() 能看到两条；
//   3. 重复上报（桥板每 3 s 重播）是幂等的，不会串槽；
//   4. 拔出其中一个槽，另一个槽的会话不受影响。
//
// 只驱动 ConnectionManager 的公开接口，不依赖串口、网络或真实模块。
#include "core/ConnectionManager.h"

#include <QCoreApplication>
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>

namespace {

int g_failures = 0;

void check(bool ok, const char *message)
{
    if (ok) {
        qInfo().noquote() << "  [ok]  " << message;
    } else {
        ++g_failures;
        qInfo().noquote() << "  [FAIL]" << message;
    }
}

QJsonObject moduleConfig()
{
    QJsonObject config;
    config.insert(QStringLiteral("schema"), QStringLiteral("module-transport-v1"));
    config.insert(QStringLiteral("transport_mode"), QStringLiteral("fixed_hotspot_lan"));
    config.insert(QStringLiteral("package_transport"), QStringLiteral("https"));
    return config;
}

QJsonObject attachEvent(int slot, const QString &deviceId, const QString &generation,
                        int moduleId, const QString &instance)
{
    QJsonObject event;
    event.insert(QStringLiteral("schema"), QStringLiteral("p0-control-v1"));
    event.insert(QStringLiteral("event"), QStringLiteral("attach"));
    event.insert(QStringLiteral("event_id"), 1);
    event.insert(QStringLiteral("module_id"), moduleId);
    event.insert(QStringLiteral("module_instance"), instance);
    event.insert(QStringLiteral("slot_id"), slot);
    event.insert(QStringLiteral("bridge_id"), QStringLiteral("sim-bridge-01"));
    event.insert(QStringLiteral("device_id"), deviceId);
    event.insert(QStringLiteral("binding_generation"), generation);
    event.insert(QStringLiteral("module_config"), moduleConfig());
    // p0-control-v1 信封必需字段：PbrControl::validate 缺一个就整帧拒收。
    event.insert(QStringLiteral("key_id"), QStringLiteral("01"));
    event.insert(QStringLiteral("boot_id"), QStringLiteral("11111111111111111111111111111111"));
    event.insert(QStringLiteral("session_id"), QStringLiteral("22222222222222222222222222222222"));
    event.insert(QStringLiteral("uptime_ms"), 1000);
    event.insert(QStringLiteral("ttl_ms"), 3000);
    return event;
}

QJsonObject detachEvent(int slot, const QString &deviceId, const QString &generation,
                        int moduleId, const QString &instance)
{
    QJsonObject event;
    event.insert(QStringLiteral("schema"), QStringLiteral("p0-control-v1"));
    event.insert(QStringLiteral("event"), QStringLiteral("detach"));
    event.insert(QStringLiteral("event_id"), 2);
    event.insert(QStringLiteral("module_id"), moduleId);
    event.insert(QStringLiteral("module_instance"), instance);
    event.insert(QStringLiteral("slot_id"), slot);
    event.insert(QStringLiteral("bridge_id"), QStringLiteral("sim-bridge-01"));
    // 真实桥板 detach 不带 device_id；空串时按真实载荷省略，用于覆盖这条路径。
    if (!deviceId.isEmpty())
        event.insert(QStringLiteral("device_id"), deviceId);
    event.insert(QStringLiteral("binding_generation"), generation);
    event.insert(QStringLiteral("key_id"), QStringLiteral("01"));
    event.insert(QStringLiteral("boot_id"), QStringLiteral("11111111111111111111111111111111"));
    event.insert(QStringLiteral("session_id"), QStringLiteral("22222222222222222222222222222222"));
    event.insert(QStringLiteral("uptime_ms"), 2000);
    event.insert(QStringLiteral("ttl_ms"), 3000);
    return event;
}

QString dumpSlots(const QVariantList &list)
{
    QStringList parts;
    for (const QVariant &value : list) {
        const QVariantMap slot = value.toMap();
        parts << QStringLiteral("slot%1 bound=%2 instance=%3")
                     .arg(slot.value("slot").toInt())
                     .arg(slot.value("bound").toBool() ? QStringLiteral("yes")
                                                       : QStringLiteral("no"))
                     .arg(slot.value("instance").toString());
    }
    return parts.join(QStringLiteral(" | "));
}

QString dumpCards(const QVariantList &cards)
{
    QStringList parts;
    for (const QVariant &value : cards) {
        const QVariantMap card = value.toMap();
        parts << QStringLiteral("%1[%2]")
                     .arg(card.value("instance").toString())
                     .arg(card.value("state").toString());
    }
    return parts.join(QStringLiteral(" | "));
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    ConnectionManager connection;

    const QString generationA = QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    const QString generationB = QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    const QString deviceA = QStringLiteral("dev-a-slot0");
    const QString deviceB = QStringLiteral("dev-b-slot1");

    qInfo().noquote() << "== 1. 初始状态 ==";
    check(connection.slotStatus().size() == 2, "槽位固定两条（slot 0/1）");
    qInfo().noquote() << "  " << dumpSlots(connection.slotStatus());

    qInfo().noquote() << "== 2. 两个模块同时接入 ==";
    connection.attach(attachEvent(0, deviceA, generationA, 81, QStringLiteral("sim-module-a")));
    connection.attach(attachEvent(1, deviceB, generationB, 82, QStringLiteral("sim-module-b")));

    const QVariantList slotList = connection.slotStatus();
    check(slotList.size() == 2, "仍然只有两个槽");
    check(slotList.at(0).toMap().value("bound").toBool(), "slot 0 已绑定");
    check(slotList.at(1).toMap().value("bound").toBool(), "slot 1 已绑定");
    check(slotList.at(0).toMap().value("instance").toString() == QStringLiteral("sim-module-a"),
          "slot 0 指向模块 A");
    check(slotList.at(1).toMap().value("instance").toString() == QStringLiteral("sim-module-b"),
          "slot 1 指向模块 B");
    qInfo().noquote() << "  " << dumpSlots(slotList);

    const QVariantList cards = connection.cards();
    check(cards.size() == 2, "cards() 同时给出两条");
    qInfo().noquote() << "  cards:" << dumpCards(cards);

    qInfo().noquote() << "== 3. 重复上报（桥板每 3 s 重播 run 一次）==";
    connection.attach(attachEvent(0, deviceA, generationA, 81, QStringLiteral("sim-module-a")));
    connection.attach(attachEvent(1, deviceB, generationB, 82, QStringLiteral("sim-module-b")));
    const QVariantList afterReplay = connection.slotStatus();
    check(afterReplay.at(0).toMap().value("instance").toString() == QStringLiteral("sim-module-a"),
          "重播后 slot 0 没有串槽");
    check(afterReplay.at(1).toMap().value("instance").toString() == QStringLiteral("sim-module-b"),
          "重播后 slot 1 没有串槽");
    check(connection.cards().size() == 2, "重播后仍是两条");

    qInfo().noquote() << "== 4. 同槽换设备：旧代次必须被拒 ==";
    const QString generationC = QStringLiteral("dddddddddddddddddddddddddddddddd");
    connection.attach(attachEvent(0, QStringLiteral("dev-c-slot0"), generationC, 84,
                                  QStringLiteral("sim-module-c")));
    check(connection.slotStatus().at(0).toMap().value("instance").toString()
              == QStringLiteral("sim-module-c"),
          "新设备 C 顶替 slot 0");
    // 旧代次 A 的 attach 重播（桥板重发）：必须被拒，不能把 C 顶掉。
    connection.attach(attachEvent(0, deviceA, generationA, 81, QStringLiteral("sim-module-a")));
    check(connection.slotStatus().at(0).toMap().value("instance").toString()
              == QStringLiteral("sim-module-c"),
          "旧代次 A 的 attach 被拒，slot 0 仍是 C");
    // 旧代次 A 的 detach：同样不能解掉当前绑定。真实桥板载荷不带 device_id，
    // 这里也按空 device_id 构造，避免测试只覆盖 Pi 自造的“完整”载荷。
    connection.attach(detachEvent(0, QString(), generationA, 81, QStringLiteral("sim-module-a")));
    check(connection.slotStatus().at(0).toMap().value("bound").toBool(),
          "旧代次 A 的 detach 被拒，slot 0 仍绑定");
    qInfo().noquote() << "  " << dumpSlots(connection.slotStatus());

    qInfo().noquote() << "== 5. 拔掉当前 slot 0（真实载荷：无 device_id），slot 1 不受影响 ==";
    connection.attach(detachEvent(0, QString(), generationC, 84, QStringLiteral("sim-module-c")));
    const QVariantList afterDetach = connection.slotStatus();
    check(!afterDetach.at(0).toMap().value("bound").toBool(), "slot 0 已释放");
    check(afterDetach.at(1).toMap().value("bound").toBool(), "slot 1 仍然绑定");
    check(afterDetach.at(1).toMap().value("instance").toString() == QStringLiteral("sim-module-b"),
          "slot 1 仍指向模块 B");
    qInfo().noquote() << "  " << dumpSlots(afterDetach);

    qInfo().noquote() << "== 6. 同一模块从 slot 1 移到 slot 0（旧槽未 detach）==";
    const QString generationMoved = QStringLiteral("eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee");
    connection.attach(attachEvent(0, deviceB, generationMoved, 82, QStringLiteral("sim-module-b")));
    const QVariantList afterMove = connection.slotStatus();
    check(afterMove.at(0).toMap().value("bound").toBool(), "slot 0 接管模块 B");
    check(afterMove.at(0).toMap().value("instance").toString() == QStringLiteral("sim-module-b"),
          "slot 0 指向模块 B");
    check(!afterMove.at(1).toMap().value("bound").toBool(), "slot 1 旧绑定自动释放");
    qInfo().noquote() << "  " << dumpSlots(afterMove);

    qInfo().noquote() << "== 结果 ==";
    if (g_failures == 0) {
        qInfo().noquote() << "PASS：端侧可以同时容纳两个模块（slot 0 / slot 1 独立路由）";
    } else {
        qInfo().noquote() << "FAIL：" << g_failures << " 项不符合预期";
    }
    return g_failures == 0 ? 0 : 1;
}
