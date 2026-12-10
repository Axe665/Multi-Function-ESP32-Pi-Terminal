#pragma once
#include <QObject>
#include <QVariantList>
#include <QTextToSpeech>
#include <QProcess>
#include <QTimer>
#include <functional>
#include <QSettings>
#include <QScopedPointer>
#include <QBluetoothLocalDevice>
#include <QNetworkAccessManager>
#include <QVariantMap>
#include <QUrl>
#include <QImage>
#include <QColor>
#include <QSet>
#include <QPointer>
#include <QHash>
#include <QVector>
#include <atomic>
#include <thread>
#include "RemovableStorage.h"
#include "SystemVolume.h"
class QSoundEffect;

class SystemTools : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList logs READ logs NOTIFY changed)
    Q_PROPERTY(QString network READ network NOTIFY changed)
    Q_PROPERTY(QString filesRoot READ filesRoot CONSTANT)
    Q_PROPERTY(QVariantList removableDevices READ removableDevices NOTIFY removableDevicesChanged)
    Q_PROPERTY(bool speechEnabled READ speechEnabled NOTIFY changed)
    Q_PROPERTY(bool speechNotifyEnabled READ speechNotifyEnabled NOTIFY changed)
    Q_PROPERTY(bool speechAdviceEnabled READ speechAdviceEnabled NOTIFY changed)
    // v2.3：建议播报拆项后的四个属性，QML 直接绑定（缺 Q_PROPERTY 时
    // QML 读到的是 undefined，绑定会打印 "Unable to assign [undefined] to bool"）。
    Q_PROPERTY(bool autoAdviceSpeechEnabled READ autoAdviceSpeechEnabled NOTIFY changed)
    Q_PROPERTY(int autoAdviceIntervalMin READ autoAdviceIntervalMin NOTIFY changed)
    Q_PROPERTY(QString autoAdviceRisk READ autoAdviceRisk NOTIFY changed)
    Q_PROPERTY(bool morningDigestEnabled READ morningDigestEnabled NOTIFY changed)
    // 自动锁屏前 15 秒的提醒（只弹横幅）与它的语音。语音默认关：
    // 提醒本身不打扰，出声会打断安静环境。
    Q_PROPERTY(bool lockReminderEnabled READ lockReminderEnabled NOTIFY changed)
    Q_PROPERTY(bool lockReminderSpeech READ lockReminderSpeech NOTIFY changed)
    // 锁屏前提醒提前多少秒（可选 15/30/60）。是「提前量」不是总时长，
    // 总时长仍归「自动锁屏」管。
    Q_PROPERTY(int lockReminderSeconds READ lockReminderSeconds NOTIFY changed)
    // 云端建议是否算「夜间建议」：开着时，云端自动推理在推理时段内给出的建议
    // 会走「夜间语音 / 早晨聚合」那套；关着时云端建议一律不出声（只弹通知，
    // 连「自动播报」也跳过它）。默认关：不改变云用户原有的安静体验。
    Q_PROPERTY(bool cloudNightAdviceEnabled READ cloudNightAdviceEnabled NOTIFY changed)
    // 低电量提醒（20% / 10% 各一次）与它的语音。默认都开：
    // 电量掉到 20% 而不出声，用户可能真的一路用到关机。
    Q_PROPERTY(bool batteryLowNotify READ batteryLowNotify NOTIFY changed)
    Q_PROPERTY(bool batteryLowSpeech READ batteryLowSpeech NOTIFY changed)
    // 充电检测方式："trend"（默认，看电压趋势）或 "crate"（读桥板 MAX17043 的
    // CRATE 寄存器，需要固件支持）。只有接了桥板、且机器没有标准 ACPI 电池时
    // 才有意义 —— 笔记本直接用内核给的 status，不需要这一项。
    Q_PROPERTY(QString chargeDetectMode READ chargeDetectMode NOTIFY changed)
    Q_PROPERTY(bool weatherAutoAnnounce READ weatherAutoAnnounce NOTIFY changed)
    Q_PROPERTY(int speechQuietStartMin READ speechQuietStartMin NOTIFY changed)
    Q_PROPERTY(int speechQuietEndMin READ speechQuietEndMin NOTIFY changed)
    Q_PROPERTY(SystemVolume* systemVolume READ systemVolume CONSTANT)
    Q_PROPERTY(QString voiceId READ voiceId NOTIFY voiceChanged)
    Q_PROPERTY(QString voiceName READ voiceName NOTIFY voiceChanged)
    Q_PROPERTY(QVariantList voiceOptions READ voiceOptions NOTIFY voiceChanged)
    Q_PROPERTY(bool voiceTestMode READ voiceTestMode NOTIFY voiceChanged)
    Q_PROPERTY(QVariantList audioOutputs READ audioOutputs NOTIFY audioOutputsChanged)
    Q_PROPERTY(QString audioOutputDevice READ audioOutputDevice NOTIFY audioOutputsChanged)
    Q_PROPERTY(QString audioOutputName READ audioOutputName NOTIFY audioOutputsChanged)
    Q_PROPERTY(bool duckMediaForSpeech READ duckMediaForSpeech NOTIFY audioFocusChanged)
    Q_PROPERTY(bool speechActive READ speechActive NOTIFY audioFocusChanged)
    Q_PROPERTY(double mediaGain READ mediaGain NOTIFY audioFocusChanged)
    Q_PROPERTY(double interfaceScale READ interfaceScale NOTIFY changed)
    Q_PROPERTY(QVariantMap deviceStatus READ deviceStatus NOTIFY changed)
    Q_PROPERTY(bool hotspotBusy READ hotspotBusy NOTIFY changed)
    Q_PROPERTY(bool powerActionBusy READ powerActionBusy NOTIFY changed)
    Q_PROPERTY(QUrl wallpaper READ wallpaper NOTIFY changed)
    Q_PROPERTY(double launcherOpacity READ launcherOpacity NOTIFY changed)
    Q_PROPERTY(double moduleOpacity READ moduleOpacity NOTIFY changed)
    Q_PROPERTY(bool energySaving READ energySaving NOTIFY changed)
    // 报告 §6.4：记录保留期限（天）。0 表示永久保留。
    Q_PROPERTY(int retentionDays READ retentionDays NOTIFY changed)
    // 报告 §14 适老化：大字号模式。在 Theme 的 token 之上再放大一档。
    // 不是替换 Theme，而是让 Theme.scaleFactor 叠加，避免两套字号体系。
    Q_PROPERTY(bool largeText READ largeText NOTIFY changed)
    Q_PROPERTY(QString uiLanguage READ uiLanguage NOTIFY changed)
    Q_PROPERTY(bool musicNetworkOnline READ musicNetworkOnline NOTIFY musicNetworkChanged)
public:
    Q_INVOKABLE QString saveCameraFrame(const QString &frame, const QUrl &destination);
    Q_INVOKABLE QString cameraPhotoPath() const;
    // 内置网络电视频道表（qrc:/tv/china.json）。QML 的 XHR 默认禁止读本地文件，
    // 所以由 C++ 读取后交给 QML 解析。
    Q_INVOKABLE QString tvChannelData() const;
    // 仅用于性能/回归测试：TERMINAL_TV_URL 直接指定一个 HLS 源，跳过频道表。
    Q_INVOKABLE QString tvTestUrl() const { return qEnvironmentVariable("TERMINAL_TV_URL"); }

    // 测试/演示用：指定启动时直接播放的频道名（TERMINAL_TV_CHANNEL=浙江卫视）。
    Q_INVOKABLE QString tvChannelName() const { return qEnvironmentVariable("TERMINAL_TV_CHANNEL"); }
    // 仅用于开发期自动化：设置 TERMINAL_TV_AUTOPLAY=1 时自动进入电视页并播放首个频道
    Q_INVOKABLE bool tvAutoplay() const;
    // 仅测试：TERMINAL_TV_FULLSCREEN=1 时进入电视页即全屏。
    Q_INVOKABLE bool tvForceFullscreen() const { return qEnvironmentVariableIsSet("TERMINAL_TV_FULLSCREEN"); }
    bool musicNetworkOnline() const { return musicNetworkOnline_; }
    double launcherOpacity() const { return qBound(0.0,settings_.value("launcherOpacity",0.65).toDouble(),1.0); }
    double moduleOpacity() const { return qBound(0.0,settings_.value("moduleOpacity",0.65).toDouble(),1.0); }
    Q_INVOKABLE void setLauncherOpacity(double value);
    Q_INVOKABLE void setModuleOpacity(double value);
    bool energySaving() const { return settings_.value("energySaving", true).toBool(); }
    int retentionDays() const { return settings_.value("privacy/retentionDays", 365).toInt(); }
    bool largeText() const { return settings_.value("accessibility/largeText", false).toBool(); }
    QString uiLanguage() const { return settings_.value("uiLanguage", QStringLiteral("zh")).toString(); }
    Q_INVOKABLE void setEnergySaving(bool value);
    // 只接受 0/30/90/180/365；其他值拒绝，避免写入无意义保留期。
    Q_INVOKABLE bool setRetentionDays(int days);
    // 方案 §8.4：磁盘水位要能在设置页看到，而不是只在写入失败时暴露。
    Q_INVOKABLE qint64 diskAvailableBytes() const;
    // 方案 §5.7：带屏机在设置页配网（nmcli）。
    // 异步扫描：同步 nmcli 会阻塞 UI 线程，看起来像卡死。
    Q_PROPERTY(bool wifiScanning READ wifiScanning NOTIFY wifiScanningChanged)
    Q_INVOKABLE void scanWifi();
    // 结构化扫描结果（SSID/信号/加密/是否已连），供 OOBE 联网页这类需要
    // 信号强度与加密状态的地方用；wifiScanFinished(QStringList) 保留给旧调用点。
    Q_PROPERTY(QVariantList wifiNetworks READ wifiNetworks NOTIFY wifiNetworksChanged)
    QVariantList wifiNetworks() const { return wifiNetworks_; }
    bool wifiScanning() const { return wifiScanning_; }
    QVariantList wifiNetworks_;
    // 异步连接：同步 nmcli 会阻塞 UI 20 s，用户看不到"连没连上"。
    Q_PROPERTY(bool wifiConnecting READ wifiConnecting NOTIFY wifiConnectingChanged)
    Q_INVOKABLE void connectWifi(const QString &ssid, const QString &password);
    Q_INVOKABLE void disconnectWifi();    // 方案 §4.3：本地推理期间暂停非必要后台（媒体/浏览器/天气），完成后恢复。
    Q_PROPERTY(bool backgroundPaused READ backgroundPaused NOTIFY backgroundPausedChanged)
    Q_INVOKABLE void pauseBackground();
    Q_INVOKABLE void resumeBackground();
    bool backgroundPaused() const { return backgroundPaused_; }
    // 本地推理超时（毫秒），默认 60 s；设置页可改。
    Q_PROPERTY(int adviceTimeoutMs READ adviceTimeoutMs WRITE setAdviceTimeoutMs NOTIFY adviceTimeoutMsChanged)
    // 文案模型总开关：关闭后 advice.req 带 rewrite=false，daemon 连子进程都不拉，
    // 建议直接走规则模板。设置页据此把超时档位置灰（两个控件不能互相打架）。
    Q_PROPERTY(bool adviceTextEnabled READ adviceTextEnabled WRITE setAdviceTextEnabled NOTIFY adviceTextEnabledChanged)
    int adviceTimeoutMs() const;
    bool adviceTextEnabled() const;
    void setAdviceTimeoutMs(int value);
    void setAdviceTextEnabled(bool enabled);
    bool wifiConnecting() const { return wifiConnecting_; }
    Q_INVOKABLE void setLargeText(bool value);
    Q_INVOKABLE void setUiLanguage(const QString &language);
    // QML 页面持久化少量自有状态。键名必须落在允许的前缀里（当前只有 "time/"），
    // 以免页面脚本改写 trusted/* 等宿主信任记录；写入有大小上限。
    Q_INVOKABLE QString settingsRead(const QString &key, const QString &fallback = QString()) const;
    Q_INVOKABLE bool settingsWrite(const QString &key, const QString &value);

    // ---- 用户数据作用域 ----
    //
    // 页面级状态（时间/天气/布局/关于/计算器/音乐/助手偏好）与便签、绘图这类
    // 用户文件，都必须挂在当前登录用户下：切用户要换成另一个人的，删号/清除
    // 数据要一起删掉。宿主偏好（uiLanguage、energySaving、trusted/* 等）不在
    // 这个作用域里，它们属于设备而不是某个账户。
    //
    // 未登录（或访客）时 activeUserId 为空：页面设置读写退化为「不持久化」，
    // 用户文件读写返回失败，避免把某个人的数据写到设备级位置。
    void setActiveUserId(const QString &userId);
    QString activeUserId() const { return activeUserId_; }
    // <AppLocalData>/users/<userId>；未登录返回空串。
    Q_INVOKABLE QString userDataRoot() const;
    // 用户文件的绝对路径（便签页显示「保存位置」用）。
    Q_INVOKABLE QString userFilePath(const QString &name) const;
    Q_INVOKABLE QString userFileRead(const QString &name) const;
    Q_INVOKABLE bool userFileWrite(const QString &name, const QString &text);
    Q_INVOKABLE bool userFileExists(const QString &name) const;
    // 整目录删除（清除用户数据 / 删号）。返回是否成功（目录不存在也算成功）。
    bool removeUserDataRoot(const QString &userId) const;
    // 重建用户级 QSettings（清除数据或外部改动后调用）。QSettings 会把值缓存在
    // 内存里，删了 ini 文件它照样返回旧值，必须换一个新实例。
    Q_INVOKABLE void reloadUserScope();
    explicit SystemTools(QObject *parent = nullptr);
    ~SystemTools() override;
    QStringList logs() const { return logs_; }
    QString network() const;
    QString filesRoot() const;
    QVariantList removableDevices() const { return removableStorage_.devices(); }
    Q_INVOKABLE void openRemovableDevice(const QString &id) { removableStorage_.open(id); }
    // 把 "@usb/<id>/<相对路径>" 解析成挂载点下的真实路径；非法、未挂载或越界返回空串。
    Q_INVOKABLE QString resolveRemovablePath(const QString &location, bool creating) const
    {
        return removableStorage_.resolve(location, creating);
    }
    // U 盘根目录下的备份文件（*.optbk），按修改时间倒序；只给界面展示名字与时间。
    Q_INVOKABLE QVariantList removableBackups(const QString &id) const;
    // 往 U 盘写一个 UTF-8 文本文件（恢复码导出用），路径走 "@usb/<id>/<文件名>"。
    Q_INVOKABLE bool writeRemovableText(const QString &location, const QString &text) const;
    Q_INVOKABLE QString fileDisplayPath(const QString &relative) const;
    Q_INVOKABLE QVariantList files(const QString &relative) const;
    Q_INVOKABLE QUrl fileUrl(const QString &relative) const;
    Q_INVOKABLE QString fileLocation(const QString &name) const;
    // 本地音乐元数据：缓存命中立即返回；未命中时返回占位（title=文件名），
    // 后台 ffprobe/ffmpeg 完成后发 localMusicMetadataChanged(relative)，调用方重读。
    // 异步是为了不在 GUI 线程里等 ffprobe(2.5s) + ffmpeg(4s)。
    Q_INVOKABLE QVariantMap localMusicMetadata(const QString &relative);
    Q_INVOKABLE bool createFile(const QString &relative, const QString &text);
    Q_INVOKABLE QVariantList recentFiles() const;
    Q_INVOKABLE void rememberFile(const QString &relative);
    Q_INVOKABLE QString read(const QString &relative) const;
    Q_INVOKABLE bool editable(const QString &relative) const;
    Q_INVOKABLE bool openWithDefault(const QString &relative);
    Q_INVOKABLE bool write(const QString &relative, const QString &text);
    Q_INVOKABLE bool makeDirectory(const QString &relative);
    Q_INVOKABLE bool rename(const QString &from, const QString &to);
    Q_INVOKABLE bool remove(const QString &relative);
    bool speechEnabled() const { return settings_.value("speech", true).toBool(); }
    // 语音播报分类：重要通知（安全/连接）与智能建议分开控制，
    // 避免用户只想听建议却被迫听所有系统提醒。
    bool speechNotifyEnabled() const { return settings_.value("speechNotify", true).toBool(); }
    bool speechAdviceEnabled() const { return settings_.value("speechAdvice", true).toBool(); }
    Q_INVOKABLE void setSpeechNotifyEnabled(bool enabled);
    Q_INVOKABLE void setSpeechAdviceEnabled(bool enabled);
    // v2.3：建议播报拆成三件独立的事——
    //   speechAdvice  = 手动点「提建议」后播报（原开关，默认开）
    //   autoAdvice    = 自动播报：按间隔检查，达到风险门槛就播（默认开、60 分钟、仅严重）
    //   morningDigest = 早晨聚合播报：夜间建议攒到静默时段结束一次性播（默认关）
    // autoAdviceRisk 取值："alert"（仅严重）/ "watch"（严重与关注）/ "all"（全部）。
    bool autoAdviceSpeechEnabled() const
    { return settings_.value("speechAutoAdvice", true).toBool(); }
    Q_INVOKABLE void setAutoAdviceSpeechEnabled(bool enabled);
    int autoAdviceIntervalMin() const
    { return qBound(1, settings_.value("speechAutoAdviceIntervalMin", 60).toInt(), 240); }
    Q_INVOKABLE void setAutoAdviceIntervalMin(int minutes);
    QString autoAdviceRisk() const
    {
        const QString value = settings_.value("speechAutoAdviceRisk",
                                              QStringLiteral("alert")).toString();
        return (value == QLatin1String("watch") || value == QLatin1String("all"))
                   ? value : QStringLiteral("alert");
    }
    Q_INVOKABLE void setAutoAdviceRisk(const QString &risk);
    bool morningDigestEnabled() const
    { return settings_.value("speechMorningDigest", false).toBool(); }
    Q_INVOKABLE void setMorningDigestEnabled(bool enabled);
    // 锁屏前提醒：默认开。由 SessionManager 在剩余 15 秒时发 lockReminderDue，
    // 是否真的提示由这两个开关决定（C++ 的计时层不依赖设置层）。
    bool lockReminderEnabled() const
    { return settings_.value("lockReminder", true).toBool(); }
    Q_INVOKABLE void setLockReminderEnabled(bool enabled);
    bool lockReminderSpeech() const
    { return settings_.value("lockReminderSpeech", false).toBool(); }
    Q_INVOKABLE void setLockReminderSpeech(bool enabled);
    int lockReminderSeconds() const
    { return qBound(5, settings_.value("lockReminderSeconds", 15).toInt(), 120); }
    Q_INVOKABLE void setLockReminderSeconds(int seconds);
    bool cloudNightAdviceEnabled() const
    { return settings_.value("cloudNightAdvice", false).toBool(); }
    Q_INVOKABLE void setCloudNightAdviceEnabled(bool enabled);
    bool batteryLowNotify() const
    { return settings_.value("batteryLowNotify", true).toBool(); }
    Q_INVOKABLE void setBatteryLowNotify(bool enabled);
    bool batteryLowSpeech() const
    { return settings_.value("batteryLowSpeech", true).toBool(); }
    Q_INVOKABLE void setBatteryLowSpeech(bool enabled);
    QString chargeDetectMode() const
    {
        const QString v = settings_.value("chargeDetectMode", QStringLiteral("trend")).toString();
        return v == QLatin1String("crate") ? v : QStringLiteral("trend");
    }
    Q_INVOKABLE void setChargeDetectMode(const QString &mode);
    // v2.3：播报静音时段（只影响“要不要发声”，不影响夜间推理何时跑）。
    // 原「静默时段」一个设置同时管了推理时间窗与播报安静，两者被耦合在一个
    // 选项里；拆开后推理时段仍归守护进程（advice.night 的 start/end），
    // 这里只管播报。默认与推理时段一致（23:00–07:00）。
    int speechQuietStartMin() const
    { return qBound(0, settings_.value("speech/quietStartMin", 23 * 60).toInt(), 24 * 60 - 1); }
    int speechQuietEndMin() const
    { return qBound(0, settings_.value("speech/quietEndMin", 7 * 60).toInt(), 24 * 60 - 1); }
    Q_INVOKABLE void setSpeechQuietHours(int startMin, int endMin);
    // 当前是否处在播报静音时段内（start == end 视为“全天不禁音”）。
    Q_INVOKABLE bool inSpeechQuietHours(int nowMinute) const;
    // v2.3：天气自动播报，跟随整点报时（报时关着时设置页置灰不可点）。
    bool weatherAutoAnnounce() const
    { return settings_.value("weather/autoAnnounce", false).toBool(); }
    Q_INVOKABLE void setWeatherAutoAnnounce(bool enabled);
    SystemVolume *systemVolume() { return &systemVolume_; }
    bool duckMediaForSpeech() const { return settings_.value("duckMediaForSpeech", true).toBool(); }
    bool speechActive() const { return speechActive_; }
    double mediaGain() const { return duckMediaForSpeech() && speechActive_ ? 0.2 : 1.0; }
    Q_INVOKABLE void setDuckMediaForSpeech(bool enabled);
    // 语音音色：微软音色常驻；BanG Dream 六套只在测试模式（彩蛋）里出现。
    QString voiceId() const { return settings_.value("ttsVoice", QStringLiteral("xiaoxiao")).toString(); }
    bool voiceTestMode() const { return settings_.value("ttsVoiceTestMode", false).toBool(); }
    QVariantList voiceOptions() const;
    QString voiceName() const;
    Q_INVOKABLE QString voiceDisplayName(const QString &id) const;
    Q_INVOKABLE bool voiceAvailable(const QString &id) const;
    Q_INVOKABLE void setVoice(const QString &id);
    Q_INVOKABLE void previewVoice(const QString &id);
    // 给后续功能用：用指定音色播报任意文本（同样走 300 字上限/单槽合并/降音）。
    Q_INVOKABLE void speakWithVoice(const QString &text, const QString &id);
    // 当前引擎与声库是否可用；UI/新功能可用它决定是否给播报入口。
    Q_INVOKABLE bool speechReady() const;
    Q_INVOKABLE void setVoiceTestMode(bool enabled);
    // 播报输出设备：空串 = 跟随系统；列表来自 Qt Multimedia 当前可见的输出设备。
    QVariantList audioOutputs() const;
    QString audioOutputDevice() const { return settings_.value("ttsOutputDevice").toString(); }
    QString audioOutputName() const;
    Q_INVOKABLE void setAudioOutputDevice(const QString &id);
    double interfaceScale() const { return qBound(1.0, settings_.value("interface_scale", 1.0).toDouble(), 1.5); }
    Q_INVOKABLE void setInterfaceScale(double scale);
    QVariantMap deviceStatus() const { return deviceStatus_; }
    Q_INVOKABLE void refreshStatus();
    Q_INVOKABLE void setBluetoothEnabled(bool enabled);
    // v2.3：返回 true 表示「已接受播报」（含异步排队），false 表示静默早退
    // （总开关关、空文本、引擎缺失）。Speech 的播放队列据此判断要不要占住队列，
    // 否则一次静默失败会让后续播报一直等到看门狗超时。
    Q_INVOKABLE bool speak(const QString &text);
    Q_INVOKABLE void remember(const QString &url);
    Q_INVOKABLE void removeBookmark(const QString &url);
    Q_INVOKABLE QStringList bookmarks() const;
    Q_INVOKABLE void setSpeechEnabled(bool enabled);
    Q_INVOKABLE void hotspot(bool enabled);
    void acquireHotspotLease(const QString &owner);
    void releaseHotspotLease(const QString &owner);
    Q_INVOKABLE bool powerActionBusy() const { return powerActionBusy_; }
    Q_INVOKABLE void requestPowerAction(const QString &action);
    QUrl wallpaper() const;
    Q_INVOKABLE QColor wallpaperColor(double x, double y, double width, double height) const;
    Q_INVOKABLE QUrl monochromeIcon(const QString &name, bool white) const;
    // 任意单色着色：危险操作要把图标染成 Theme.danger，二值化的 monochromeIcon 做不到。
    Q_INVOKABLE QUrl tintedIcon(const QString &name, const QColor &color) const;
    Q_INVOKABLE bool setWallpaper(const QUrl &url);
    Q_INVOKABLE bool setFileWallpaper(const QString &relative);
    Q_INVOKABLE void captureKeyboardTarget();
    Q_INVOKABLE void captureKeyboardTargetItem(QObject *target);
    // P1-10：显式清空键盘目标。QML 在键盘隐藏、页面切换、关闭视图时调用
    // （例如 dismissScreenKeyboard()），避免按键投给已销毁/已切走的输入框。
    //
    // 注意：不在 FocusOut 里无条件清空 —— 浮层键盘（qml/FloatingKeyboard.qml）
    // 的按键是 Qt.StrongFocus，点击它们会让输入框先丢失焦点，无条件清空会让
    // 整个键盘无处投递。真正「谁该接收这一次按键」由 SystemTools.cpp 的
    // pickKeyboardTarget() 在每次按键时按当前焦点重新判定，缓存只作回退。
    Q_INVOKABLE void clearKeyboardTarget();
    Q_INVOKABLE void keyboardCommit(const QString &text);
    Q_INVOKABLE void keyboardBackspace();
    Q_INVOKABLE void keyboardReturn();
    Q_INVOKABLE QStringList pinyinCandidates(const QString &code) const;
    Q_INVOKABLE void recordPinyinSelection(const QString &code, const QString &word);
    bool hotspotBusy() const { return hotspotBusy_; }
    void log(const QString &text);
signals:
    void wifiScanningChanged();
    void wifiScanFinished(const QStringList &networks);
    void wifiNetworksChanged();
    void wifiConnectingChanged();
    void wifiConnectFinished(bool ok, const QString &message);
    void backgroundPausedChanged();
    void adviceTimeoutMsChanged();
    void adviceTextEnabledChanged();
    void voiceChanged();
    void audioOutputsChanged();
    void audioFocusChanged();
    void changed();
    void removableDevicesChanged();
    void removableDeviceInserted(QString name);
    void removableDeviceReady(QString location);
    void removableDeviceError(QString message);
    void notification(QString message);
    void hotspotLeaseReady(QString owner, bool ready);
    void musicNetworkChanged();
    // 异步元数据就绪：relative 是 localMusicMetadata() 的入参，调用方据此重读缓存。
    void localMusicMetadataChanged(const QString &relative);
    // 状态分组通知：refreshStatus 只在对应组真的变化时才发。deviceStatus 的
    // Q_PROPERTY 仍挂 changed()（保持 QML 绑定兼容），这几条给新代码做精细刷新。
    void networkChanged();
    void powerChanged();
    void memoryChanged();
    void storageChanged();
    void bluetoothChanged();
private:
    SystemVolume systemVolume_;
    bool speechActive_ = false;
    void setSpeechActive(bool active);
    RemovableStorage removableStorage_;
    bool eventFilter(QObject *watched, QEvent *event) override;
    QPointer<QObject> keyboardTarget_;
    struct PinyinCandidate { QString word; int weight = 0; };
    // 后台线程构建的局部结果，完成后整体回投 GUI 线程 swap 进下面两张表。
    struct PinyinDictionaries {
        QHash<QString, QVector<PinyinCandidate>> characters;
        QHash<QString, QVector<PinyinCandidate>> phrases;
        // 简拼索引：音节首字母串 -> 词。phrases.tsv 第 4 列（旧文件没有则整张为空）。
        QHash<QString, QVector<PinyinCandidate>> abbrs;
    };
    QHash<QString, QVector<PinyinCandidate>> characterPinyin_;
    QHash<QString, QVector<PinyinCandidate>> phrasePinyin_;
    QHash<QString, QVector<PinyinCandidate>> abbrPinyin_;
    // 下面几张表只由 GUI 线程读写：解析线程只产出 PinyinDictionaries。
    // phrasePinyin_ 的有序 key 表（前缀索引）：切不开拼音时用 lower_bound 定位。
    QVector<QString> phraseKeys_;
    // 词频/上下文缓存：词典就绪或首次用到时从 QSettings 一次性预读，之后打分只查内存。
    // imePair 与 lastCommittedWord_ 都要 mutable：ensureImeUsageCache() 是 const
    // （pinyinCandidates 是 const 查询），回读时得写这两个成员。
    mutable QHash<QString, int> imeUsageCache_;   // "code/word" -> 次数
    mutable QHash<QString, int> imePairCache_;    // "上一词/本词" -> 次数
    mutable bool imeUsageCacheReady_ = false;
    mutable QString lastCommittedWord_;
    // 用户自造词（自动学）：code -> 词列表（单 code ≤5），写入顺序用于 2000 个 code 的淘汰。
    mutable QHash<QString, QStringList> imeUserCache_;
    mutable QStringList imeUserOrder_;
    mutable bool imeUserCacheReady_ = false;
    // 按键结果缓存：同一输入串重复请求直接命中；满 32 条按插入顺序淘汰（FIFO）。
    mutable QHash<QString, QStringList> candidateCache_;
    mutable QList<QString> candidateCacheOrder_;
    void ensureImeUsageCache() const;
    void ensureImeUserCache() const;
    void learnUserWord(const QString &code, const QString &word);
    static QString normalizePinyinCode(const QString &input);
    void loadPinyinDictionaries();
    static PinyinDictionaries parsePinyinDictionaries(const std::atomic<bool> &abort);
    void applyPinyinDictionaries(PinyinDictionaries data);
    // 词典是 46 万行（jieba 34.9 万 + pinyin 6.5 万 + phrases 4.7 万），
    // 同步解析会把主线程占住数秒，首帧渲染不出来。已加载直接返回；未加载则
    // 启动后台任务并立即返回，未就绪期间的查询拿到空列表（不阻塞等待）。
    void ensurePinyinDictionaries() const;
    mutable bool dictionariesLoaded_ = false;
    mutable bool dictionariesLoading_ = false;
    // 解析线程只读 qrc、不碰成员；析构时置 abort 再 join，避免退出时等待整轮解析。
    std::thread pinyinThread_;
    std::atomic<bool> pinyinAbort_{false};
    QTextToSpeech speech_;
    QProcess speechProcess_;
    QSoundEffect *speechSound_ = nullptr;
    enum SpeechEngine { SpeechNone, SpeechFlite, SpeechEspeak };
    SpeechEngine speechEngine_ = SpeechNone;
    QString speechWavePath_;
    int speechSerial_ = 0;
    void playSpeechWave(const QString &path);
    void bindDefaultAudioOutput();
    void finishSpeechAudio();
    bool musicNetworkOnline_ = false;
    QNetworkAccessManager musicNetworkManager_;
    QTimer musicNetworkProbeTimer_;
    void probeMusicNetwork();
    QTimer speechTimeout_;
    QString speechProgram_, pendingSpeech_;
    bool qtChineseVoice_ = false;
    void startPendingSpeech();
    // flite 中文引擎：外部进程 + 音色单元目录；不可用时静默回退旧引擎。
    QStringList ttsDataRoots() const;
    QString voiceUnitsDir(const QString &id) const;
    QString voiceBankFile(const QString &id) const;
    QString englishVoiceFile() const;
    QString fliteDataDir() const;
    QString fliteBinary() const;
    bool fliteReady(const QString &id) const;
    mutable QHash<QString, bool> voiceReadyCache_;
    QStringList logs_;
    QSettings settings_;
    // 页面级设置按用户分文件：<AppConfig>/users/<userId>/settings.ini。
    // 与上面那台 settings_ 分开，宿主偏好绝不能跟着切用户变。
    QScopedPointer<QSettings> userSettings_;
    QString activeUserId_;
    QBluetoothLocalDevice bluetooth_;
    QVariantMap deviceStatus_;
    // 输入法选词是高频写入，逐次 sync 会反复打 SD 卡；
    // 300ms 合并成一次落盘。
    QTimer settingsSyncTimer_;
    bool hotspotBusy_ = false;
    bool wifiScanning_ = false;
    bool wifiConnecting_ = false;
    bool backgroundPaused_ = false;
    bool powerActionBusy_ = false;
    bool hotspotActive_ = false, hotspotKnown_ = false, hotspotQueryBusy_ = false;
    // 本机热点（pi-module-ap）的 SSID：wlan0 正在广播它自己的名字。
    // WiFi 列表必须把它藏起来、connectWifi 必须拒绝它——Pi 连自己的 AP 会把
    // wlan0 从 AP 切成 station：模块（192.168.50.x）立刻掉线，热点网段也会
    // 与 eth0 的边链路抢路由。
    QString apSsid_;
    bool apSsidLoaded_ = false;
    bool apSsidQueryRunning_ = false;
    void loadApSsid(std::function<void()> done = {});
    QSet<QString> hotspotLeases_;
    QSet<QString> pendingHotspotLeases_;
    bool hotspotOpenedByTerminal_ = false;
    bool hotspotUserPinned_ = false;
    void queryHotspot(std::function<void(bool, bool)> done = {});
    // disconnectWifi 第二步：先异步拿到无线接口名（iface 为空=没找到），再发 disconnect。
    void completeDisconnectWifi(const QString &iface);
    void setHotspot(bool enabled, std::function<void(bool, bool)> done = {});
    void processHotspotLeaseRequests();
    void completeHotspotLeaseRequests(bool ready);
    QString hotspotOwnershipMarker() const;
    void setHotspotOwnershipMarker(bool owned);
    mutable QUrl sampledWallpaper_;
    mutable QImage wallpaperSample_;
    QString safePath(const QString &relative, bool creating = false) const;
    QHash<QString, QVariantMap> localMusicMetadataCache_;
    // 正在后台解析的条目：同一文件不重复起 ffprobe/ffmpeg。
    QSet<QString> localMusicPending_;
    void finishLocalMusicMetadata(const QString &relative, const QVariantMap &metadata);
};
