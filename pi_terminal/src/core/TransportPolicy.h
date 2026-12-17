#pragma once

#include <QDebug>
#include <QHostAddress>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QString>

// Product profiles select one or two session lanes (docs/design/module-ble-transport.md §1).
// The PBR1 control channel is independent and never carries package/business payloads.
//
// 传输模式：
//   fixed_hotspot_lan  LAN-only，只走 LAN 业务 lane
//   fixed_ble          BLE-only，只走 BLE 业务 lane（LAN 只用于临时配对入口/热点包）
//   dual_ble_first     双模，优先 BLE，BLE 链路故障回退 LAN
//   dual_lan_first     双模，优先 LAN，LAN 链路故障回退 BLE
//
// 本结构只做纯判定（不碰网络/蓝牙），便于单元测试与避免 ConnectionManager 判据分叉。
struct TransportPolicy final {
    enum class Mode { Invalid, BleOnly, LanOnly, DualBleFirst, DualLanFirst };
    enum class Package { Invalid, ActiveDataLane, HttpUrl, HotspotHttp };
    // 故障分类：只有链路故障允许双模换 lane；安全失败直接报错（§1.1）。
    enum class FailureClass { Link, Security };

    // 换 lane 决策结果。
    struct SwitchDecision {
        bool switchLane = false;   // 允许切到 nextTransport
        bool exhausted = false;    // 双模但已用尽 3 次切换预算
        quint8 nextTransport = 0;  // 1=BLE 2=LAN
    };

    static constexpr int kMaxLaneSwitches = 3;

    Mode mode = Mode::Invalid;
    Package package = Package::Invalid;

    static Mode parseMode(const QString &name) {
        if (name == QLatin1String("fixed_ble")) return Mode::BleOnly;
        if (name == QLatin1String("fixed_hotspot_lan")) return Mode::LanOnly;
        if (name == QLatin1String("dual_ble_first")) return Mode::DualBleFirst;
        if (name == QLatin1String("dual_lan_first")) return Mode::DualLanFirst;
        return Mode::Invalid;
    }

    // §E-8：三个合法包通道值必须与 fromProfile() 的解析集完全一致。
    // "data"=走当前数据链路；"hotspot_lan"=另租一次热点；"http"=按 profile 里的 package_url 走普通 HTTP。
    static Package parsePackage(const QString &name) {
        if (name == QLatin1String("data")) return Package::ActiveDataLane;
        if (name == QLatin1String("http")) return Package::HttpUrl;
        if (name == QLatin1String("hotspot_lan")) return Package::HotspotHttp;
        return Package::Invalid;
    }

    static bool isBleMode(Mode mode) {
        return mode == Mode::BleOnly || mode == Mode::DualBleFirst || mode == Mode::DualLanFirst;
    }

    static bool validBootId(const QString &value) {
        static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{32}$"));
        return pattern.match(value).hasMatch();
    }

    // 契约要求的阻塞地址格式：小写冒号分隔 aa:bb:cc:dd:ee:ff。
    static bool validBleAddress(const QString &value) {
        static const QRegularExpression pattern(
            QStringLiteral("^([0-9a-f]{2}:){5}[0-9a-f]{2}$"));
        return pattern.match(value).hasMatch();
    }

    static bool validLanIpv4(const QString &value) {
        if (value.isEmpty()) return false;
        const QHostAddress address(value);
        return !address.isNull() && address.protocol() == QHostAddress::IPv4Protocol;
    }

    static bool validLanPort(const QJsonValue &value, int *portOut = nullptr) {
        // JSON 数字必须是整数且在 1..65535；字符串 "4580" 不算合法。
        if (!value.isDouble()) return false;
        const double raw = value.toDouble(-1.0);
        if (raw < 1.0 || raw > 65535.0 || raw != double(int(raw))) return false;
        if (portOut) *portOut = int(raw);
        return true;
    }

    // 校验模块上报的 module-transport-v1 并把校验通过的值写入 host profile。
    // - 字段存在但类型/格式错误 → 整份配置无效
    // - BLE 相关模式（fixed_ble / dual_*）缺少 boot_id/ble_name/ble_address/ble_key_ready → 无效
    // - LAN-only 固件可省略 BLE 字段；若上报了仍按格式校验
    // - 只覆盖模块上报字段与 transport_mode/package_transport；不覆盖宿主 profile 的
    //   token/trust/pin_sha256 等本地信任配置
    // - package_transport=hotspot_lan 且模块上报 lan_address/lan_port 时，
    //   package_url 固定推导为 http://<lan_address>:<lan_port+1>（模块热点 HTTP 包接口用数据端口+1）
    static bool applyModuleConfig(QJsonObject *hostProfile, const QJsonObject &moduleConfig) {
        if (!hostProfile || moduleConfig.value("schema").toString() != "module-transport-v1")
            return false;
        const auto modeName = moduleConfig.value("transport_mode").toString();
        const auto packageName = moduleConfig.value("package_transport").toString();
        const Mode mode = parseMode(modeName);
        const Package package = parsePackage(packageName);
        if (mode == Mode::Invalid || package == Package::Invalid) return false;

        // ── 新字段存在性/格式校验（§2）──
        const bool hasBootId = moduleConfig.contains(QStringLiteral("boot_id"));
        const bool hasBleName = moduleConfig.contains(QStringLiteral("ble_name"));
        const bool hasBleAddress = moduleConfig.contains(QStringLiteral("ble_address"));
        const bool hasBleKeyReady = moduleConfig.contains(QStringLiteral("ble_key_ready"));
        const bool hasLanAddress = moduleConfig.contains(QStringLiteral("lan_address"));
        const bool hasLanPort = moduleConfig.contains(QStringLiteral("lan_port"));

        QString bootId;
        if (hasBootId) {
            if (!moduleConfig.value("boot_id").isString()) return false;
            bootId = moduleConfig.value("boot_id").toString();
            if (!validBootId(bootId)) return false;
        }
        QString bleName;
        if (hasBleName) {
            if (!moduleConfig.value("ble_name").isString()) return false;
            bleName = moduleConfig.value("ble_name").toString();
            // GAP 名必须可辨识：非空且不超 248 字节（BLE 广播名上限）。
            if (bleName.trimmed().isEmpty() || bleName.toUtf8().size() > 248) return false;
        }
        QString bleAddress;
        if (hasBleAddress) {
            if (!moduleConfig.value("ble_address").isString()) return false;
            bleAddress = moduleConfig.value("ble_address").toString();
            if (!validBleAddress(bleAddress)) return false;
        }
        bool bleKeyReady = false;
        if (hasBleKeyReady) {
            if (!moduleConfig.value("ble_key_ready").isBool()) return false;
            bleKeyReady = moduleConfig.value("ble_key_ready").toBool();
        }
        // lan_address 与 lan_port 必须成对出现。
        if (hasLanAddress != hasLanPort) return false;
        QString lanAddress;
        int lanPort = 0;
        if (hasLanAddress) {
            if (!moduleConfig.value("lan_address").isString()) return false;
            lanAddress = moduleConfig.value("lan_address").toString();
            if (!validLanIpv4(lanAddress)) return false;
            if (!validLanPort(moduleConfig.value("lan_port"), &lanPort)) return false;
        }

        if (isBleMode(mode)) {
            if (!hasBootId || !hasBleName || !hasBleAddress || !hasBleKeyReady) return false;
        }
        // hotspot_lan 的包接口 = 数据端口 + 1，65535 无法推导合法端口。
        if (package == Package::HotspotHttp && hasLanAddress && lanPort >= 65535) return false;

        (*hostProfile)["transport_mode"] = modeName;
        (*hostProfile)["package_transport"] = packageName;
        // LAN 数据面是 TLS（§0.8.2），Pi 侧靠证书指纹认身份。模块把自己的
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

        // 模块上报字段优先于 profile 中的旧值；未上报的字段从 profile 清掉，
        // 避免上一次会话的 boot_id / lan_address 残留被当成本次状态。
        for (const char *key : {"boot_id", "ble_name", "ble_address", "ble_key_ready",
                                "lan_address", "lan_port"}) {
            hostProfile->remove(QLatin1String(key));
        }
        if (hasBootId) (*hostProfile)["boot_id"] = bootId;
        if (hasBleName) {
            (*hostProfile)["ble_name"] = bleName;
            QJsonObject ble = (*hostProfile).value("ble").toObject();
            ble["device_name"] = bleName;
            (*hostProfile)["ble"] = ble;
        }
        if (hasBleAddress) {
            (*hostProfile)["ble_address"] = bleAddress;
            QJsonObject ble = (*hostProfile).value("ble").toObject();
            ble["address"] = bleAddress;
            (*hostProfile)["ble"] = ble;
        }
        if (hasBleKeyReady) (*hostProfile)["ble_key_ready"] = bleKeyReady;
        if (hasLanAddress) {
            (*hostProfile)["lan_address"] = lanAddress;
            (*hostProfile)["lan_port"] = lanPort;
        }
        // hotspot_lan 的插件包接口固定为数据端口+1；模块上报的 LAN 地址优先于
        // profile 里手写的旧 package_url（契约 §2 补充）。
        if (package == Package::HotspotHttp && hasLanAddress) {
            (*hostProfile)["package_url"] =
                QStringLiteral("http://%1:%2").arg(lanAddress).arg(lanPort + 1);
        }
        // 2 种业务 lane × 3 种包通道 = 六种组合都合法；双模新增后为 4 × 3 共 12 种：
        // 包走业务 lane、另租一次热点、或按 package_url 走普通 HTTP，与业务 lane 是
        // 两条独立决策，不互相约束。
        return true;
    }

    static TransportPolicy fromProfile(const QJsonObject &profile) {
        TransportPolicy policy;
        policy.mode = parseMode(profile.value("transport_mode").toString());

        auto packageName = profile.value("package_transport").toString();
        // Default all modes to the authenticated active data lane. This keeps
        // LAN-only sensor data and .so packages strictly on LAN; a BLE-only
        // module can opt into a short-lived hotspot HTTP package lease using
        // the explicit "hotspot_lan" value.
        if (packageName.isEmpty()) packageName = QStringLiteral("data");
        policy.package = parsePackage(packageName);
        return policy;
    }

    bool valid() const { return mode != Mode::Invalid && package != Package::Invalid; }
    bool isDual() const { return mode == Mode::DualBleFirst || mode == Mode::DualLanFirst; }
    bool allowsBle() const { return mode == Mode::BleOnly || isDual(); }
    bool allowsLan() const { return mode == Mode::LanOnly || isDual(); }
    // LAN-only / dual_lan_first 始终需要 Pi 模块热点；dual_ble_first 只在尝试 LAN
    // 时才申请（调用点只在候选 lane 是 LAN 时请求）。
    bool sessionNeedsHotspot() const { return mode == Mode::LanOnly || mode == Mode::DualLanFirst; }
    bool laneNeedsHotspot(quint8 lane) const { return lane == 2 && allowsLan(); }
    bool packageUsesDataLane() const { return package == Package::ActiveDataLane; }
    bool packageNeedsHotspot() const { return package == Package::HotspotHttp; }
    bool packageNeedsHttpUrl() const { return package == Package::HttpUrl; }

    // 单一策略的初始业务 lane：1=BLE 2=LAN；Invalid 返回 0。
    quint8 initialTransport() const {
        if (!valid()) return 0;
        return (mode == Mode::LanOnly || mode == Mode::DualLanFirst) ? 2 : 1;
    }

    // 双模下另一条 lane；单模/非法返回 0。
    quint8 otherTransport(quint8 lane) const {
        if (!isDual()) return 0;
        if (lane == 2) return 1;
        if (lane == 1) return 2;
        return 0;
    }

    // 双模故障换 lane 判定。只有链路故障允许换 lane；安全失败永不换。
    // 单次 attach/手动重试周期内最多 3 次切换；用尽后 exhausted=true。
    SwitchDecision fallbackDecision(quint8 attempted, FailureClass failure, int switchesUsed) const {
        SwitchDecision decision;
        if (!valid() || failure != FailureClass::Link) return decision;
        if (attempted != 1 && attempted != 2) return decision;
        if (!isDual()) return decision;  // 单模保持 data_lost 重试，不换 lane
        const quint8 next = otherTransport(attempted);
        if (!next) return decision;
        if (switchesUsed >= kMaxLaneSwitches) {
            decision.exhausted = true;
            return decision;
        }
        decision.switchLane = true;
        decision.nextTransport = next;
        return decision;
    }

    // 非故障的主动切换（例如双模首次无密钥经 LAN 配对成功后切回 BLE）。
    // 只对双模生效，同样计入 3 次上限。
    SwitchDecision explicitSwitch(quint8 from, int switchesUsed) const {
        SwitchDecision decision;
        if (!valid() || !isDual()) return decision;
        if (from != 1 && from != 2) return decision;
        if (switchesUsed >= kMaxLaneSwitches) {
            decision.exhausted = true;
            return decision;
        }
        decision.switchLane = true;
        decision.nextTransport = otherTransport(from);
        return decision;
    }

    // LAN 目标解析：模块上报的 lan_address/lan_port 优先，缺失时回退 profile 的
    // address/port。两者都没有 → 返回 false 且 error="缺少 LAN 目标地址"
    // （这是配置缺失，不是链路故障，调用方不得据此回退）。
    static bool resolveLanTarget(const QJsonObject &profile, QString *address, quint16 *port,
                                 QString *error = nullptr) {
        const bool hasReported = profile.contains(QStringLiteral("lan_address"))
            || profile.contains(QStringLiteral("lan_port"));
        QString resolvedAddress;
        int resolvedPort = 0;
        if (hasReported) {
            // 模块上报了但字段不成对/格式错误：fail closed，不静默用旧 profile。
            if (!profile.contains(QStringLiteral("lan_address"))
                || !profile.contains(QStringLiteral("lan_port"))
                || !profile.value("lan_address").isString()
                || !validLanIpv4(profile.value("lan_address").toString())
                || !validLanPort(profile.value("lan_port"), &resolvedPort)) {
                if (error) *error = QStringLiteral("模块上报的 LAN 目标地址无效");
                return false;
            }
            resolvedAddress = profile.value("lan_address").toString();
        } else {
            const QString addressValue = profile.value("address").toString();
            const QJsonValue portValue = profile.value("port");
            const int portInt = portValue.isDouble() ? portValue.toInt(-1) : -1;
            const QHostAddress parsed(addressValue);
            if (addressValue.isEmpty() || parsed.isNull()
                || !portValue.isDouble() || portInt < 1 || portInt > 65535
                || double(portInt) != portValue.toDouble()) {
                if (error) *error = QStringLiteral("缺少 LAN 目标地址");
                return false;
            }
            // profile 的 address 允许 IPv4/IPv6（既有人工配置形态）；模块上报的
            // lan_address 按契约必须是 IPv4。
            resolvedAddress = addressValue;
            resolvedPort = portInt;
        }
        if (address) *address = resolvedAddress;
        if (port) *port = quint16(resolvedPort);
        return true;
    }
};
