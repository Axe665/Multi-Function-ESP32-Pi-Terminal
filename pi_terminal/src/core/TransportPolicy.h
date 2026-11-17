#pragma once

#include <QDebug>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>

// Product profiles select one primary session lane at a time. The PBR1
// control channel is independent and never carries package/business payloads.
struct TransportPolicy final {
    enum class Mode { Invalid, BleOnly, LanOnly };
    enum class Package { Invalid, ActiveDataLane, HttpUrl, HotspotHttp };

    Mode mode = Mode::Invalid;
    Package package = Package::Invalid;

    static bool applyModuleConfig(QJsonObject *hostProfile, const QJsonObject &moduleConfig) {
        if (!hostProfile || moduleConfig.value("schema").toString() != "module-transport-v1") return false;
        const auto mode = moduleConfig.value("transport_mode").toString();
        const auto packageName = moduleConfig.value("package_transport").toString();
        // §E-8：三个合法值必须与 fromProfile() 的解析集完全一致。
        // "data"=走当前数据链路；"hotspot_lan"=另租一次热点；
        // "http"=按 profile 里的 package_url 走普通 HTTP（需要 package_url）。
        if ((mode != "fixed_ble" && mode != "fixed_hotspot_lan") ||
            (packageName != "data" && packageName != "hotspot_lan" && packageName != "http"))
            return false;
        // 2 种业务 lane × 3 种包通道 = 六种组合都合法：包走业务 lane、
        // 另租一次热点、或按 package_url 走普通 HTTP，与业务 lane 是两条
        // 独立决策。fixed_hotspot_lan + hotspot_lan 表示业务走 LAN、
        // 插件包另租一次热点（例如包源在另一台设备上）。
        (*hostProfile)["transport_mode"] = mode;
        (*hostProfile)["package_transport"] = packageName;
        // LAN 数据面是 TLS（§0.8.1），Pi 侧靠证书指纹认身份。模块把自己的
        // SHA256 指纹（64 hex）放在 module_config 里上报，这里首次登记：
        // 没有它 connectData() 会拒绝建会话，表现为「模块接不进来」。
        const auto pin = moduleConfig.value("pin_sha256").toString();
        static const QRegularExpression kPinPattern(QStringLiteral("^[0-9a-f]{64}$"));
        if (kPinPattern.match(pin).hasMatch()) {
            const auto hostPin = (*hostProfile).value("pin_sha256").toString();
            if (hostPin.isEmpty()) {
                (*hostProfile)["pin_sha256"] = pin;
            } else if (hostPin != pin) {
                // 已登记的指纹不允许被模块单方面替换——那等于模块自己能改写
                // 信任锚。保留 host 值，让随后的 TLS 握手按预期失败。
                qWarning().noquote()
                    << "module pin_sha256 differs from host profile; keeping host value";
            }
        }
        return true;
    }

    static TransportPolicy fromProfile(const QJsonObject &profile) {
        TransportPolicy policy;
        const auto modeName = profile.value("transport_mode").toString();
        if (modeName == "fixed_ble") policy.mode = Mode::BleOnly;
        else if (modeName == "fixed_hotspot_lan") policy.mode = Mode::LanOnly;

        auto packageName = profile.value("package_transport").toString();
        // Default all modes to the authenticated active data lane. This keeps
        // LAN-only sensor data and .so packages strictly on LAN; a BLE-only
        // module can opt into a short-lived hotspot HTTP package lease using
        // the explicit "hotspot_lan" value.
        if (packageName.isEmpty()) packageName = "data";
        if (packageName == "data") policy.package = Package::ActiveDataLane;
        else if (packageName == "http") policy.package = Package::HttpUrl;
        else if (packageName == "hotspot_lan") policy.package = Package::HotspotHttp;
        // 与 applyModuleConfig() 保持同一判定（2×3 六种组合），
        // 业务 lane 与包通道是两个独立决策，不互相约束。
        return policy;
    }

    bool valid() const { return mode != Mode::Invalid && package != Package::Invalid; }
    bool allowsBle() const { return mode == Mode::BleOnly; }
    bool allowsLan() const { return mode == Mode::LanOnly; }
    bool sessionNeedsHotspot() const { return mode == Mode::LanOnly; }
    bool packageUsesDataLane() const { return package == Package::ActiveDataLane; }
    bool packageNeedsHotspot() const { return package == Package::HotspotHttp; }
    quint8 initialTransport() const { return allowsLan() ? 2 : 1; }
};
