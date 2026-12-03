#include "core/NetworkGate.h"

#include <QDebug>
#include <QVariantMap>

namespace {

// 与 Purpose 的声明顺序严格对应，allow() 用下标取名字。
const char *const kPurposeNames[] = {"browser", "music", "tv", "weather",
                                     "timesync", "updates", "advice", "other"};

}  // namespace

QString NetworkGate::purposeName(Purpose purpose) {
    return QLatin1String(kPurposeNames[int(purpose)]);
}

void NetworkGate::clearReason() {
    if (reason_.isEmpty()) return;
    reason_.clear();
    emit changed();
}

void NetworkGate::setEnabled(bool enabled) {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    reason_.clear();
    // 关闭总开关不再丢弃在途请求：调用方按用途自己收尾（持续连接立即停，
    // 一次性请求让它跑完）。这里只如实反映"不再放行新请求"。
    emit changed();
    emit settingChanged();
}

void NetworkGate::setPetAllowed(bool allowed) {
    if (petAllowed_ == allowed) return;
    petAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

void NetworkGate::setBrowserAllowed(bool allowed) {
    if (browserAllowed_ == allowed) return;
    browserAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

void NetworkGate::setMusicAllowed(bool allowed) {
    if (musicAllowed_ == allowed) return;
    musicAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

void NetworkGate::setTvAllowed(bool allowed) {
    if (tvAllowed_ == allowed) return;
    tvAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

void NetworkGate::setWeatherAllowed(bool allowed) {
    if (weatherAllowed_ == allowed) return;
    weatherAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

void NetworkGate::setTimeSyncAllowed(bool allowed) {
    if (timeSyncAllowed_ == allowed) return;
    timeSyncAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

void NetworkGate::setUpdatesAllowed(bool allowed) {
    if (updatesAllowed_ == allowed) return;
    updatesAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

void NetworkGate::setAdviceAllowedFromUi(bool allowed)
{
    // 真相源是 root 策略文件（/etc/orange-pi-terminal/network-policy.json），
    // 不是这里的运行期成员：NetworkPolicyController::refresh() 读盘后会把文件里
    // 的值经 setFeatureEnabledFromUi() 覆盖回来。
    //
    // 这个入口因此是**纯本地覆盖**，而且当前没有任何 QML 调用点 —— 联网权限页
    // （qml/NetworkPermissionsPage.qml）只编辑草稿、保存走 NetworkPolicyController
    // → polkit → root helper 写盘，理由正是「两条写路径会互相打回」。保留它是给
    // 宿主进程/无界面场景做运行期急停用的；写日志是为了它不再是一个静默失效的
    // 入口：谁调用了、什么时候会被策略刷新打回，日志里都能看见。
    if (adviceAllowed_ != allowed)
        qInfo("network gate: advice channel locally overridden to %s "
              "(not persisted; the root policy file remains the source of truth)",
              allowed ? "allowed" : "denied");
    setAdviceAllowed(allowed);
}

void NetworkGate::setAdviceAllowed(bool allowed) {
    if (adviceAllowed_ == allowed) return;
    adviceAllowed_ = allowed;
    emit changed();
    emit settingChanged();
}

bool NetworkGate::setFeatureEnabledFromUi(const QString &feature, bool enabled) {
    const QString key = feature.trimmed().toLower();
    if (key == QLatin1String("browser")) setBrowserAllowed(enabled);
    else if (key == QLatin1String("music")) setMusicAllowed(enabled);
    else if (key == QLatin1String("tv")) setTvAllowed(enabled);
    else if (key == QLatin1String("weather")) setWeatherAllowed(enabled);
    else if (key == QLatin1String("timesync")) setTimeSyncAllowed(enabled);
    else if (key == QLatin1String("updates")) setUpdatesAllowed(enabled);
    else if (key == QLatin1String("advice")) setAdviceAllowed(enabled);
    else return false;
    return true;
}

bool NetworkGate::featureEnabled(const QString &feature) const {
    const QString key = feature.trimmed().toLower();
    if (key == QLatin1String("browser")) return browserAllowed_;
    if (key == QLatin1String("music")) return musicAllowed_;
    if (key == QLatin1String("tv")) return tvAllowed_;
    if (key == QLatin1String("weather")) return weatherAllowed_;
    if (key == QLatin1String("timesync")) return timeSyncAllowed_;
    if (key == QLatin1String("updates")) return updatesAllowed_;
    if (key == QLatin1String("advice")) return adviceAllowed_;
    if (key == QLatin1String("pet")) return petAllowed_;
    return false;
}

bool NetworkGate::moduleNetworkAllowed(const QString &instance) const {
    return enabled_ && moduleAllowed_.value(instance, false);
}

bool NetworkGate::setModuleNetworkAllowed(const QString &instance, bool allowed) {
    if (instance.isEmpty()) return false;
    const bool current = moduleAllowed_.value(instance, false);
    if (current == allowed) return true;
    moduleAllowed_.insert(instance, allowed);
    emit moduleNetworkChanged(instance);
    return true;
}

bool NetworkGate::moduleFileAllowed(const QString &instance) const {
    return moduleFileAllowed_.value(instance, false);
}

bool NetworkGate::setModuleFileAllowed(const QString &instance, bool allowed) {
    if (instance.isEmpty()) return false;
    if (moduleFileAllowed_.value(instance, false) == allowed) return true;
    moduleFileAllowed_.insert(instance, allowed);
    emit moduleFileChanged(instance);
    return true;
}

// P2-11：三态更新的驱动方与边界。
//
// 这三个 setter 原来全项目没有调用方（死代码：Q_PROPERTY 永远是初值 false，
// QML 读到的状态是死的）。现在「接口就绪 / 互联网可达」两态由宿主
// TerminalApplication::initialize() 里的 initNetworkReachability() 驱动：
// 数据源是 Qt 6.1+ 的 QNetworkInformation::reachabilityChanged()，映射规则
//   Local/Site/Online → interfaceReady = true
//   Online            → internetReachable = true
//   Unknown/Disconnected → 两态都为 false（不把「接口有 IP」推导成「能上网」）
//
// 为什么驱动不放在本类：terminal_gate 只链 Qt6::Core（见 CMakeLists.txt 里
// 「联网门控：只依赖 Qt Core，单独成一个库」那段注释），引入 QtNetwork 会破坏
// 这条依赖边界，也会让 terminal_music/terminal_ui 的链接顺序变复杂。
//
// moduleLinkReady 目前仍没有驱动方：它表示「模块链路（BLE/Pogo/网桥）是否就绪」，
// 只能由传输层的实际连接状态给出（ConnectionManager / TransportBase /
// BridgeConnectionMonitor），与互联网可达性无关，不能拿 QNetworkInformation 顶替。
void NetworkGate::setInterfaceReady(bool ready) {
    if (interfaceReady_ == ready) return;
    interfaceReady_ = ready;
    emit stateChanged();
}

void NetworkGate::setModuleLinkReady(bool ready) {
    if (moduleLinkReady_ == ready) return;
    moduleLinkReady_ = ready;
    emit stateChanged();
}

void NetworkGate::setInternetReachable(bool reachable) {
    if (internetReachable_ == reachable) return;
    internetReachable_ = reachable;
    emit stateChanged();
}

bool NetworkGate::permits(Purpose purpose) const {
    if (!enabled_) return false;
    switch (purpose) {
    case Purpose::Browser: return browserAllowed_;
    case Purpose::Music: return musicAllowed_;
    case Purpose::Tv: return tvAllowed_;
    case Purpose::Weather: return weatherAllowed_;
    case Purpose::TimeSync: return timeSyncAllowed_;
    case Purpose::Updates: return updatesAllowed_;
    case Purpose::Advice: return adviceAllowed_;
    case Purpose::Other: return true;
    }
    return true;
}

bool NetworkGate::permits(const QString &purpose) const {
    const QString key = purpose.trimmed().toLower();
    const auto startsWith = [&key](const char *prefix) {
        return key == QLatin1String(prefix) || key.startsWith(QLatin1String(prefix) + QLatin1Char('.'));
    };
    if (startsWith("browser")) return permits(Purpose::Browser);
    if (startsWith("music")) return permits(Purpose::Music);
    if (startsWith("tv")) return permits(Purpose::Tv);
    if (startsWith("weather")) return permits(Purpose::Weather);
    if (startsWith("timesync")) return permits(Purpose::TimeSync);
    if (startsWith("updates")) return permits(Purpose::Updates);
    if (startsWith("advice")) return permits(Purpose::Advice);
    return permits(Purpose::Other);
}

bool NetworkGate::allow(Purpose purpose) {
    // 总开关关闭：一律拒绝，不分用途。
    if (!enabled_) {
        reason_ = QStringLiteral("network disabled: ") + purposeName(purpose);
        emit changed();
        return false;
    }
    // 总开关打开后按分功能开关判定。
    const bool allowed = permits(purpose);
    if (!allowed) {
        reason_ = QStringLiteral("feature disabled: ") + purposeName(purpose);
        emit changed();
        return false;
    }
    clearReason();
    return true;
}

bool NetworkGate::allow(const QString &purpose) {
    // 字符串入口：旧调用方与 QML 用。未知用途按 Other 处理。
    // "music.api" 这类带后缀的老写法仍然算到对应功能上。
    const QString key = purpose.trimmed().toLower();
    const auto startsWith = [&key](const char *prefix) {
        return key == QLatin1String(prefix) || key.startsWith(QLatin1String(prefix) + QLatin1Char('.'));
    };
    if (startsWith("browser")) return allow(Purpose::Browser);
    if (startsWith("music")) return allow(Purpose::Music);
    if (startsWith("tv")) return allow(Purpose::Tv);
    if (startsWith("weather")) return allow(Purpose::Weather);
    if (startsWith("timesync")) return allow(Purpose::TimeSync);
    if (startsWith("updates")) return allow(Purpose::Updates);
    if (startsWith("advice")) return allow(Purpose::Advice);
    return allow(Purpose::Other);
}

void NetworkGate::beginRequest() {
    ++inFlight_;
    emit changed();
}

void NetworkGate::endRequest() {
    if (inFlight_ > 0) --inFlight_;
    emit changed();
}

QVariantMap NetworkGate::snapshot() const {
    QVariantMap out;
    out.insert(QStringLiteral("enabled"), enabled_);
    out.insert(QStringLiteral("browser"), browserAllowed_);
    out.insert(QStringLiteral("music"), musicAllowed_);
    out.insert(QStringLiteral("tv"), tvAllowed_);
    out.insert(QStringLiteral("weather"), weatherAllowed_);
    out.insert(QStringLiteral("timesync"), timeSyncAllowed_);
    out.insert(QStringLiteral("updates"), updatesAllowed_);
    out.insert(QStringLiteral("advice"), adviceAllowed_);
    out.insert(QStringLiteral("pet"), petAllowed_);
    return out;
}

void NetworkGate::restore(const QVariantMap &values) {
    if (values.contains(QStringLiteral("enabled")))
        setEnabled(values.value(QStringLiteral("enabled")).toBool());
    if (values.contains(QStringLiteral("browser")))
        setBrowserAllowed(values.value(QStringLiteral("browser")).toBool());
    if (values.contains(QStringLiteral("music")))
        setMusicAllowed(values.value(QStringLiteral("music")).toBool());
    if (values.contains(QStringLiteral("tv")))
        setTvAllowed(values.value(QStringLiteral("tv")).toBool());
    if (values.contains(QStringLiteral("weather")))
        setWeatherAllowed(values.value(QStringLiteral("weather")).toBool());
    if (values.contains(QStringLiteral("pet")))
        setPetAllowed(values.value(QStringLiteral("pet")).toBool());
    if (values.contains(QStringLiteral("timesync")))
        setTimeSyncAllowed(values.value(QStringLiteral("timesync")).toBool());
    if (values.contains(QStringLiteral("updates")))
        setUpdatesAllowed(values.value(QStringLiteral("updates")).toBool());
    if (values.contains(QStringLiteral("advice")))
        setAdviceAllowed(values.value(QStringLiteral("advice")).toBool());
}
