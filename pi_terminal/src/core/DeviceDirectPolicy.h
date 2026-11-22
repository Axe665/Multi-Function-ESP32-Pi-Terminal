#pragma once

#include <QJsonObject>
#include <QString>

// 设备直连（device-direct）模块的判定。
//
// 背景：PBR 业务数据通道（BLE / 热点 LAN + 会话挑战）适合「模块 = 一堆传感器，
// 数据走桥板透传」的形态。但另一类模块自带完整业务服务端（例如把采集结果
// 直接暴露成 HTTPS 接口），它的数据面**不属于**桥板，也不该让宿主去猜
// transport_mode 的取值。这类模块用三个字段把自己描述清楚：
//
//   "business_adapter": "xiaotian_https_v2"   ← 业务面协议名（宿主据此选通道）
//   "https_port": 8443                        ← 业务面端口（模块自己监听）
//   "transport_mode": "device_https"          ← 新固件的显式声明（旧固件可缺）
//
// 判定只看这三条**取值是否自洽**，不认 module_id、不认模块名。宿主不预置
// profile，也不要求 token——认证材料由 provision 流程单独生成（证书指纹固定
// 写进配对文件），所以「缺 profile」在这条路径上不是错误。
//
// 这就是「换模块不用改宿主」的落点：新模块只要按上面三条自描述，宿主就会
// 把它当设备直连模块接进来；页面与数据通道从页面目录装配（见 DeviceCatalog），
// 宿主代码一行不用动。
struct DeviceDirectPolicy final {
    // module_config 是否声明了「自带业务服务端」。
    static bool declared(const QJsonObject &moduleConfig)
    {
        const QString adapter = moduleConfig.value(QStringLiteral("business_adapter")).toString();
        if (adapter.isEmpty()) return false;
        const int port = moduleConfig.value(QStringLiteral("https_port")).toInt(0);
        if (port <= 0 || port > 65535) return false;
        const QString mode = moduleConfig.value(QStringLiteral("transport_mode")).toString();
        // 新固件显式写 device_https；旧固件仍报 fixed_hotspot_lan（数据在 LAN 上，
        // 只是协议是 HTTPS 而不是 PBR 数据通道）——两者都接受，因为判据是
        // business_adapter + https_port 这组取值，transport_mode 只是补充说明。
        return mode.isEmpty() || mode == QLatin1String("device_https")
            || mode == QLatin1String("fixed_hotspot_lan");
    }

    // 业务面协议名（宿主据此选择通道实现）。
    static QString adapter(const QJsonObject &moduleConfig)
    {
        return moduleConfig.value(QStringLiteral("business_adapter")).toString();
    }
};
