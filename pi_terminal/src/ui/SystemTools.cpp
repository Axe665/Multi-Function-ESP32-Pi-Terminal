#include "SystemTools.h"
#include "i18n/Translations.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkInterface>
#include <QStandardPaths>
#include <QTimer>
#include <QProcess>
#include <QSettings>
#include <QDateTime>
#include <QSaveFile>
#include <QStorageInfo>
#include <QDesktopServices>
#include <QUrl>
#include <QImageReader>
#include <QRegularExpression>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>
#include <QNetworkReply>
#include <QHash>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QQuickItem>
#include <QSoundEffect>
#include <QMediaDevices>
#include <QAudioDevice>
#include <QProcessEnvironment>
#ifdef Q_OS_LINUX
#include <sys/resource.h>
#endif
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QTextStream>
#include <QCryptographicHash>
#include <QRegularExpression>
#include <cmath>

namespace {
// UI 审计（P3）：TTS 输入按 UTF-16 码元 left(300) 截断会切断代理对——
// emoji、部分生僻字都是代理对，下游 flite/espeak 会拿到半个码点，
// 表现为末尾乱码/替换字符。这里按"不切断代理对"截断：left(n) 保留
// [0, n)，若第 n-1 个码元是高代理，说明低代理被切掉，往前退一个码元。
QString truncateForSpeech(const QString &text, int maxUnits = 300) {
    if (maxUnits <= 0 || text.size() <= maxUnits) return text;
    int cut = maxUnits;
    if (cut > 0 && text.at(cut - 1).isHighSurrogate()) --cut;
    return text.left(cut);
}
}  // namespace

QString SystemTools::saveCameraFrame(const QString &frame, const QUrl &destination) {
    const auto path=destination.isLocalFile()?destination.toLocalFile():destination.scheme().isEmpty()?destination.toString():QString{};
    if (!QDir::isAbsolutePath(path)) return "请输入本机文件的完整路径";
    if (!frame.startsWith("data:image/png;base64,") || frame.size()>8*1024*1024) return "照片数据无效";
    const auto decoded=QByteArray::fromBase64Encoding(frame.mid(22).toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || QImage::fromData(decoded.decoded,"PNG").isNull()) return "PNG 照片无法解码";
    if (QFileInfo::exists(path)) return "同名文件已存在，请更换文件名";
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(decoded.decoded)!=decoded.decoded.size() || !file.commit())
        return "保存失败："+file.errorString();
    return {};
}
QString SystemTools::cameraPhotoPath() const {
    auto directory=QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if(!QFileInfo(directory).isDir())directory=QDir::homePath();
    return QDir(directory).filePath("camera-"+QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz")+".png");
}

bool SystemTools::tvAutoplay() const {
    return qEnvironmentVariableIsSet("TERMINAL_TV_AUTOPLAY");
}

QString SystemTools::tvChannelData() const {
    QFile file(QStringLiteral(":/tv/china.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning().noquote() << i18n::t(QStringLiteral("内置电视频道表缺失: %1")).arg(file.fileName());
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

QVariantMap SystemTools::localMusicMetadata(const QString &relative) {
    if (localMusicMetadataCache_.contains(relative)) return localMusicMetadataCache_.value(relative);
    const auto path = safePath(relative);
    if (path.isEmpty() || !QFileInfo(path).isFile()) return {};
    // 首次未命中：先返回占位（文件名），真实元数据在后台解析。
    // 旧实现在 GUI 线程里 waitForFinished(2500) + waitForFinished(4000)：
    // 列表滚动/点歌时一次最多冻 6.5 s。
    const QVariantMap placeholder{
        {QStringLiteral("title"), QFileInfo(path).completeBaseName()}};
    if (localMusicPending_.contains(relative)) return placeholder;
    const auto ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    if (ffprobe.isEmpty()) {
        localMusicMetadataCache_.insert(relative, placeholder);
        return placeholder;
    }
    localMusicPending_.insert(relative);

    auto *probe = new QProcess(this);
    connect(probe, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, probe, relative, path](int code, QProcess::ExitStatus status) {
        const QByteArray output = probe->readAllStandardOutput();
        probe->deleteLater();
        if (status != QProcess::NormalExit || code != 0) {
            finishLocalMusicMetadata(relative, QVariantMap{
                {QStringLiteral("title"), QFileInfo(path).completeBaseName()}});
            return;
        }
        const auto object = QJsonDocument::fromJson(output).object();
        const auto format = object.value(QStringLiteral("format")).toObject();
        const auto tags = format.value(QStringLiteral("tags")).toObject();
        auto tag = [&tags](const QStringList &keys) {
            for (const auto &key : keys)
                if (!tags.value(key).toString().isEmpty()) return tags.value(key).toString();
            return QString{};
        };
        QVariantMap result{
            {QStringLiteral("title"), tag({QStringLiteral("title"), QStringLiteral("TITLE")})},
            {QStringLiteral("artist"), tag({QStringLiteral("artist"), QStringLiteral("ARTIST"), QStringLiteral("album_artist"), QStringLiteral("ALBUM_ARTIST")})},
            {QStringLiteral("album"), tag({QStringLiteral("album"), QStringLiteral("ALBUM")})},
            {QStringLiteral("genre"), tag({QStringLiteral("genre"), QStringLiteral("GENRE")})},
            {QStringLiteral("year"), tag({QStringLiteral("date"), QStringLiteral("DATE"), QStringLiteral("year"), QStringLiteral("YEAR")})},
            {QStringLiteral("duration"), format.value(QStringLiteral("duration")).toString().toDouble() * 1000.0}
        };
        if (result.value(QStringLiteral("title")).toString().isEmpty())
            result.insert(QStringLiteral("title"), QFileInfo(path).completeBaseName());

        const auto coverDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
            + QStringLiteral("/music-covers");
        const auto key = QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha1).toHex();
        const auto cover = QDir(coverDir).filePath(QString::fromLatin1(key) + QStringLiteral(".jpg"));
        if (QFileInfo::exists(cover)) {
            result.insert(QStringLiteral("coverUrl"), QUrl::fromLocalFile(cover).toString());
            finishLocalMusicMetadata(relative, result);
            return;
        }
        const auto ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        if (ffmpeg.isEmpty()) {
            finishLocalMusicMetadata(relative, result);
            return;
        }
        QDir().mkpath(coverDir);
        auto *extract = new QProcess(this);
        connect(extract, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, extract, cover, relative, result](int extractCode, QProcess::ExitStatus extractStatus) {
            extract->deleteLater();
            QVariantMap finalResult = result;
            if (extractStatus == QProcess::NormalExit && extractCode == 0
                && QFileInfo(cover).isFile()) {
                finalResult.insert(QStringLiteral("coverUrl"), QUrl::fromLocalFile(cover).toString());
            } else {
                QFile::remove(cover);
            }
            finishLocalMusicMetadata(relative, finalResult);
        });
        connect(extract, &QProcess::errorOccurred, this,
                [this, extract, cover, relative, result](QProcess::ProcessError) {
            extract->deleteLater();
            QFile::remove(cover);
            finishLocalMusicMetadata(relative, result);
        });
        // 4 s 上限，与旧 waitForFinished(4000) 一致：超时 kill 后 finished 仍会到。
        QTimer::singleShot(4000, extract, [extract] {
            if (extract->state() != QProcess::NotRunning) extract->kill();
        });
        extract->start(ffmpeg, {QStringLiteral("-y"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                                QStringLiteral("-i"), path,
                                QStringLiteral("-map"), QStringLiteral("0:v:0"),
                                QStringLiteral("-frames:v"), QStringLiteral("1"), cover});
    });
    connect(probe, &QProcess::errorOccurred, this,
            [this, probe, relative, path](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        probe->deleteLater();
        finishLocalMusicMetadata(relative, QVariantMap{
            {QStringLiteral("title"), QFileInfo(path).completeBaseName()}});
    });
    // 2.5 s 上限，与旧 waitForFinished(2500) 一致。
    QTimer::singleShot(2500, probe, [probe] {
        if (probe->state() != QProcess::NotRunning) probe->kill();
    });
    probe->start(ffprobe, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-print_format"), QStringLiteral("json"),
        QStringLiteral("-show_entries"), QStringLiteral("format_tags:format=duration:stream=codec_type,disposition:stream_tags"), path});
    return placeholder;
}

void SystemTools::finishLocalMusicMetadata(const QString &relative, const QVariantMap &metadata) {
    // 同一文件的 finished/errorOccurred 可能都到：只认第一次收尾。
    if (!localMusicPending_.contains(relative)) return;
    localMusicPending_.remove(relative);
    // 空结果也缓存：坏文件不该每次滚动列表都重试一遍。
    localMusicMetadataCache_.insert(relative, metadata);
    emit localMusicMetadataChanged(relative);
}

void SystemTools::probeMusicNetwork() {
    QNetworkRequest request(QUrl(QStringLiteral("https://www.baidu.com/")));
    request.setTransferTimeout(2500);
    auto *reply=musicNetworkManager_.head(request);
    connect(reply,&QNetworkReply::finished,this,[this,reply] {
        const bool online=reply->error()==QNetworkReply::NoError;
        reply->deleteLater();
        if(musicNetworkOnline_==online)return;
        musicNetworkOnline_=online; emit musicNetworkChanged();
    });
}
void SystemTools::setLauncherOpacity(double value) {
    if(!std::isfinite(value))return;
    settings_.setValue("launcherOpacity",qBound(0.0,value,1.0));emit changed();
}
void SystemTools::setModuleOpacity(double value) {
    if(!std::isfinite(value))return;
    settings_.setValue("moduleOpacity",qBound(0.0,value,1.0));emit changed();
}
void SystemTools::setLargeText(bool value) {
    if (largeText() == value) return;
    settings_.setValue("accessibility/largeText", value);
    settings_.sync();
    emit changed();
}

bool SystemTools::setRetentionDays(int days) {
    // 只允许四个明确档位；0 表示永久保留。
    if (days != 0 && days != 30 && days != 90 && days != 180 && days != 365) return false;
    if (retentionDays() == days) return true;
    settings_.setValue("privacy/retentionDays", days);
    settings_.sync();
    emit changed();
    return true;
}

void SystemTools::setEnergySaving(bool value) {
    if (energySaving() == value) return;
    settings_.setValue("energySaving", value); settings_.sync(); emit changed();
}
namespace {
// Pages may only persist their own state. "trusted/" and the host preferences
// share the same QSettings file, so an unscoped write from QML would be a way
// around the plugin trust prompt.
const QStringList &pageSettingPrefixes() {
    // layout/：应用卡片顺序（编辑模式确认后由 AppLauncher 写入）。
    // about/：本机名称（只落在应用设置里，不写 hostname）。
    // calc/：计算器历史（持久化，重启后仍在）。
    // music/：播放模式与随机开关（MusicPlayer 持久化，重启后保持）。
    // advice/：助手面板的显示偏好（打开动画样式）。注意建议的忽略规则不走这里，
    //          由 HypervisorClient 直接写 QSettings 的 advice/ignored/*。
    static const QStringList prefixes{QStringLiteral("time/"), QStringLiteral("weather/"),
                                      QStringLiteral("layout/"), QStringLiteral("about/"),
                                      QStringLiteral("calc/"), QStringLiteral("music/"),
                                      QStringLiteral("advice/"),
                                      // notes/：便签的导出偏好（U 盘导出格式）。
                                      QStringLiteral("notes/")};
    return prefixes;
}
constexpr int kPageSettingMaxKey = 96;
constexpr int kPageSettingMaxBytes = 16384;
bool pageSettingKeyAllowed(const QString &key) {
    if (key.isEmpty() || key.size() > kPageSettingMaxKey) return false;
    for (const auto &prefix : pageSettingPrefixes())
        if (key.startsWith(prefix) && key.size() > prefix.size()) return true;
    return false;
}
}
QString SystemTools::settingsRead(const QString &key, const QString &fallback) const {
    if (!pageSettingKeyAllowed(key)) return fallback;
    // 未登录/访客：页面状态一律不持久化，读到的是默认值。
    if (!userSettings_) return fallback;
    return userSettings_->value(key, fallback).toString();
}
bool SystemTools::settingsWrite(const QString &key, const QString &value) {
    if (!pageSettingKeyAllowed(key)) { qWarning("page settings: rejected key %s", qPrintable(key.left(96))); return false; }
    if (value.toUtf8().size() > kPageSettingMaxBytes) { qWarning("page settings: value too large for %s", qPrintable(key)); return false; }
    if (!userSettings_) return false;
    userSettings_->setValue(key, value);
    userSettings_->sync();
    return true;
}

// ---- 用户数据作用域 ----
//
// 为什么要有这一层：便签、绘图、计算器历史、天气城市、音乐登录态原本都写在
// 设备级位置（home 下的固定文件或共享的 QSettings），于是切用户不换、清数据
// 不删。这里给它们一个统一的根：<AppLocalData>/users/<userId>/，页面设置另用
// <AppConfig>/users/<userId>/settings.ini。
//
// userId 是不透明串，仍然做一次字符集校验 —— 它会拼进路径。
namespace {
bool validUserIdSegment(const QString &userId) {
    if (userId.isEmpty() || userId.size() > 64) return false;
    for (const QChar c : userId) {
        if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != QLatin1Char('-')
            && c != QLatin1Char('_'))
            return false;
    }
    return true;
}
// 用户文件只允许单层文件名：挡掉 "../"、绝对路径和子目录。
bool validUserFileName(const QString &name) {
    if (name.isEmpty() || name.size() > 96) return false;
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) return false;
    if (name == QLatin1String(".") || name == QLatin1String("..")) return false;
    for (const QChar c : name) {
        if (!(c.isLetterOrNumber() && c.unicode() < 128) && c != QLatin1Char('-')
            && c != QLatin1Char('_') && c != QLatin1Char('.'))
            return false;
    }
    return true;
}
QString userConfigDir(const QString &userId) {
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        + QStringLiteral("/users/") + userId;
}
}  // namespace

void SystemTools::setActiveUserId(const QString &userId) {
    if (activeUserId_ == userId) return;
    activeUserId_.clear();
    userSettings_.reset();
    if (validUserIdSegment(userId)) {
        const QString dir = userConfigDir(userId);
        QDir().mkpath(dir);
        const QString path = dir + QStringLiteral("/settings.ini");
        userSettings_.reset(new QSettings(path, QSettings::IniFormat));
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
        activeUserId_ = userId;
    }
    emit changed();
}

QString SystemTools::userDataRoot() const {
    if (!validUserIdSegment(activeUserId_)) return {};
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/users/") + activeUserId_;
}

QString SystemTools::userFilePath(const QString &name) const {
    if (!validUserFileName(name)) return {};
    const QString root = userDataRoot();
    if (root.isEmpty()) return {};
    return root + QStringLiteral("/files/") + name;
}

QString SystemTools::userFileRead(const QString &name) const {
    const QString path = userFilePath(name);
    if (path.isEmpty()) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(file.readAll());
}

bool SystemTools::userFileWrite(const QString &name, const QString &text) {
    const QString path = userFilePath(name);
    if (path.isEmpty()) return false;
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    file.write(text.toUtf8());
    return file.commit();
}

bool SystemTools::userFileExists(const QString &name) const {
    const QString path = userFilePath(name);
    return !path.isEmpty() && QFileInfo::exists(path);
}

void SystemTools::reloadUserScope()
{
    userSettings_.reset();
    if (!validUserIdSegment(activeUserId_)) return;
    const QString dir = userConfigDir(activeUserId_);
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/settings.ini");
    userSettings_.reset(new QSettings(path, QSettings::IniFormat));
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
    emit changed();
}

bool SystemTools::removeUserDataRoot(const QString &userId) const {
    if (!validUserIdSegment(userId)) return false;
    bool ok = true;
    const QString localRoot = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/users/") + userId;
    if (QFileInfo::exists(localRoot)) ok = QDir(localRoot).removeRecursively() && ok;
    const QString configRoot = userConfigDir(userId);
    if (QFileInfo::exists(configRoot)) ok = QDir(configRoot).removeRecursively() && ok;
    return ok;
}
void SystemTools::setUiLanguage(const QString &language) {
    const auto normalized = language == QStringLiteral("en") ? QStringLiteral("en") : QStringLiteral("zh");
    if (uiLanguage() == normalized) return;
    settings_.setValue("uiLanguage", normalized); settings_.sync();
    // QML 的 I18n 读 uiLanguage 自身切换；C++ 侧（日志/播报/错误提示）靠这里同步。
    i18n::setEnglish(normalized == QStringLiteral("en"));
    emit changed();
}
SystemTools::SystemTools(QObject *p) : QObject(p), speech_(this) {
    qApp->installEventFilter(this);
    // 不在构造函数里解析词典（46 万行，Pi 3B 上 2–6 s），也不在首帧窗口里解析。
    // 启动 3 s 后丢到后台线程，GUI 线程只在完成回调里拿一次结果，首屏不再被占住。
    QTimer::singleShot(3000, this, [this] { ensurePinyinDictionaries(); });
    settingsSyncTimer_.setSingleShot(true);
    settingsSyncTimer_.setInterval(300);
    connect(&settingsSyncTimer_, &QTimer::timeout, this, [this] { settings_.sync(); });
    musicNetworkProbeTimer_.setInterval(10000);
    connect(&musicNetworkProbeTimer_,&QTimer::timeout,this,&SystemTools::probeMusicNetwork);
    musicNetworkProbeTimer_.start();
    QTimer::singleShot(0,this,&SystemTools::probeMusicNetwork);
    // The terminal UI text is Chinese, but the host OS may use an English
    // locale. Select Mandarin explicitly instead of letting the speech
    // backend choose its default voice.
    speech_.setLocale(QLocale(QStringLiteral("zh_CN")));
    for (const auto &locale : speech_.availableLocales())
        if (locale.language() == QLocale::Chinese) { speech_.setLocale(locale); qtChineseVoice_ = true; break; }
    speechProgram_ = QStandardPaths::findExecutable("espeak-ng");
    connect(&speech_, &QTextToSpeech::stateChanged, this, [this](QTextToSpeech::State state) {
        if (qtChineseVoice_) setSpeechActive(state == QTextToSpeech::Speaking);
    });
    speechTimeout_.setSingleShot(true); speechTimeout_.setInterval(15000);
    // 音频设备枚举会拉起 GStreamer/PulseAudio，Pi 上要几百毫秒到几秒；
    // 推迟到首帧之后，避免拖慢冷启动（只延后枚举，不改任何渲染路径）。
    QTimer::singleShot(2500, this, [this] {
        auto *mediaDevices = new QMediaDevices(this);
        connect(mediaDevices, &QMediaDevices::audioOutputsChanged, this, [this] {
            const QString wanted = audioOutputDevice();
            if (!wanted.isEmpty()) {
                bool found = false;
                for (const auto &device : QMediaDevices::audioOutputs()) {
                    if (QString::fromUtf8(device.id()) == wanted) { found = true; break; }
                }
                if (!found) {
                    settings_.remove("ttsOutputDevice");
                    settings_.sync();
                    log(i18n::t(QStringLiteral("所选播报输出设备已断开，改回跟随系统")));
                }
            }
            emit audioOutputsChanged();
        });
    });
    connect(&speechTimeout_, &QTimer::timeout, this, [this] {
        speechProcess_.kill();
        if (speechSound_) speechSound_->stop();
        pendingSpeech_.clear();
        if (!speechWavePath_.isEmpty()) QFile::remove(speechWavePath_);
        setSpeechActive(false);
    });
    connect(&speechProcess_, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus) {
        speechTimeout_.stop();
        if (code != 0) log(i18n::t(QStringLiteral("语音播报失败，请检查音频输出：%1")).arg(QString::fromUtf8(speechProcess_.readAllStandardError()).left(160)));
        if (speechEngine_ == SpeechFlite) {
            const QString wav = speechWavePath_;
            if (code == 0 && !wav.isEmpty() && QFileInfo::exists(wav)) {
                playSpeechWave(wav);
            } else {
                if (!wav.isEmpty()) QFile::remove(wav);
                speechWavePath_.clear();
                if (!pendingSpeech_.isEmpty()) startPendingSpeech();
                else setSpeechActive(false);
            }
            return;
        }
        startPendingSpeech();
        if (speechProcess_.state() == QProcess::NotRunning) setSpeechActive(false);
    });
    connect(&speechProcess_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) { speechTimeout_.stop(); pendingSpeech_.clear(); setSpeechActive(false); log(i18n::t(QStringLiteral("无法启动中文语音引擎"))); }
    });
    connect(&removableStorage_, &RemovableStorage::changed, this, &SystemTools::removableDevicesChanged);
    connect(&removableStorage_, &RemovableStorage::inserted, this, &SystemTools::removableDeviceInserted);
    connect(&removableStorage_, &RemovableStorage::ready, this, &SystemTools::removableDeviceReady);
    connect(&removableStorage_, &RemovableStorage::error, this, &SystemTools::removableDeviceError);
    auto *timer = new QTimer(this); timer->setInterval(5000); connect(timer,&QTimer::timeout,this,&SystemTools::refreshStatus); timer->start();
    connect(&bluetooth_,&QBluetoothLocalDevice::hostModeStateChanged,this,[this](auto) { refreshStatus(); });
    connect(&bluetooth_,&QBluetoothLocalDevice::errorOccurred,this,[this](auto error) {
        log(i18n::t(QStringLiteral("蓝牙操作失败：%1")).arg(static_cast<int>(error)));
        refreshStatus();
    });
    hotspotOpenedByTerminal_ = QFileInfo::exists(hotspotOwnershipMarker());
    refreshStatus();
    if (hotspotOpenedByTerminal_) {
        // Recover an AP lease after an unclean process exit. Give the PBR1
        // bridge time to announce attached modules and reacquire the lease.
        QTimer::singleShot(15000, this, [this] {
            if (!hotspotOpenedByTerminal_ || hotspotUserPinned_ ||
                !hotspotLeases_.isEmpty() || !pendingHotspotLeases_.isEmpty()) return;
            queryHotspot([this](bool known, bool active) {
                if (!known || !hotspotLeases_.isEmpty() ||
                    !pendingHotspotLeases_.isEmpty() || hotspotUserPinned_) return;
                if (!active) {
                    hotspotOpenedByTerminal_ = false;
                    setHotspotOwnershipMarker(false);
                    return;
                }
                setHotspot(false, [this](bool ok, bool stillActive) {
                    if (ok && !stillActive) {
                        hotspotOpenedByTerminal_ = false;
                        setHotspotOwnershipMarker(false);
                    }
                });
            });
        });
    }
}

// P1-10：浮层键盘的目标解析。三个自由函数只在本文件内使用，
// 不放进头文件（SystemTools.h 的接口保持不变）。
namespace {

// 能否接收输入法提交的「文本输入控件」判定。
// 与改造前的启发式保持同一份规则：先按 QML 类型继承判断（QQuickTextInput /
// QQuickTextEdit），再退回类名匹配 —— WebEngine 的 RenderWidget、
// TextField 的包装类型既不是那两个 QQuick 类型，也不一定以 TextInput 命名。
bool acceptsTextInput(QObject *object) {
    if (!object) return false;
    const auto name = QString::fromLatin1(object->metaObject()->className());
    return object->inherits("QQuickTextInput") || object->inherits("QQuickTextEdit") ||
           name.contains("TextInput") || name.contains("TextField") ||
           name.contains("TextEdit") || name.contains("TextArea") ||
           name.contains("RenderWidget") || name.contains("WebEngine");
}

// 缓存的键盘目标是否还能投递。QPointer 只解决「对象已被销毁」，
// 解决不了「输入框所在页面/弹层已经隐藏」；向不可见的 QQuickItem 投递
// 输入法事件会被静默丢弃，表现就是「键盘打字没反应」。
// 非 QQuickItem 的目标（WebEngine 内部对象等）无法判断，按可用处理。
bool keyboardTargetUsable(QObject *object) {
    if (!object) return false;
    if (auto *item = qobject_cast<QQuickItem *>(object))
        return item->isVisible() && item->isEnabled();
    return true;
}

// 本次按键要投递的目标：
//   1) 当前焦点是文本控件 → 就用它，并更新缓存（修掉「目标残留」：
//      用户换了输入框，按键立刻跟到新输入框，而不是继续打进旧的）；
//   2) 否则回退到缓存目标（用户点了浮层键盘的按钮，焦点被按钮拿走，
//      此时必须继续打到刚才那个输入框）；
//   3) 缓存目标已不可用（销毁/隐藏）→ 清空并丢弃这次按键。
QObject *pickKeyboardTarget(QPointer<QObject> *cached) {
    if (QObject *focus = QGuiApplication::focusObject()) {
        if (acceptsTextInput(focus) && keyboardTargetUsable(focus)) {
            if (cached->data() != focus) *cached = focus;
            return focus;
        }
    }
    if (!keyboardTargetUsable(cached->data())) {
        cached->clear();
        return nullptr;
    }
    return cached->data();
}

}  // namespace

bool SystemTools::eventFilter(QObject *watched, QEvent *event) {
    // P1-10：键盘目标的生命周期管理。
    //
    // 原实现只在 FocusIn 时记录 keyboardTarget_，从不清理：焦点离开输入框后
    // （切页面、关闭弹层、点别的控件），浮层键盘仍然把按键投给那个旧输入框，
    // 表现是「键盘没反应」或「文字打到了别处」。QPointer 只解决对象销毁，
    // 解决不了「焦点已经换了」。
    //
    // 为什么 FocusOut 不「立即无条件清空」：qml/FloatingKeyboard.qml 是同一
    // 窗口内的浮层，点击它的按键时输入框先失去焦点（按键是 Qt.StrongFocus 的
    // IconButton），无条件清空会让整个浮层键盘无处投递——这正是原实现干脆
    // 不做 FocusOut 清理的原因。现在的规则：
    //   · FocusIn 进文本控件 → 直接更新目标（用户换输入框时按键立刻跟过去）；
    //   · FocusOut → 推迟到事件循环末尾再判定当前焦点：
    //       焦点变成另一个文本控件 → 换成它；
    //       焦点变空（窗口失活/视图销毁）→ 清空（没有可投递对象，留着就是残留）；
    //       焦点被浮层键盘按钮拿走 → 保留，否则键盘「按一下就没反应」；
    //   · 目标对象被销毁 → 清空（QPointer 也会同时置空）。
    // 另外提供 Q_INVOKABLE clearKeyboardTarget()，让 QML 在键盘隐藏、页面切换
    // 这些「C++ 看不到的语义时刻」显式清空（例如 dismissScreenKeyboard()）。
    // 投递侧也再兜一层：pickKeyboardTarget() 每次都以当前焦点为准，缓存只作回退。
    if (event->type() == QEvent::FocusIn) {
        if (acceptsTextInput(watched)) keyboardTarget_ = watched;
    } else if (event->type() == QEvent::FocusOut) {
        // 父项要求：目标失焦时清空。但「立即无条件清空」会破坏浮层键盘
        // （点键盘按钮时输入框先失焦，之后按键无处投递），所以这里推迟到
        // 事件循环末尾再判定当前焦点：
        //   · 焦点已经变成另一个文本控件 → 清（交给 FocusIn 覆盖，缓存不留旧值）；
        //   · 焦点为空（窗口失活/视图销毁）→ 清（没有可投递对象，留着就是残留）；
        //   · 焦点是被非文本控件拿走（浮层键盘的 StrongFocus 按键）→ 保留，
        //     否则键盘会「按一下就没反应」。
        QPointer<QObject> leaving = keyboardTarget_;
        if (leaving && watched == leaving.data()) {
            QTimer::singleShot(0, this, [this, leaving] {
                if (keyboardTarget_.data() != leaving.data()) return;  // 已被新焦点更新
                QObject *focus = QGuiApplication::focusObject();
                if (acceptsTextInput(focus) && keyboardTargetUsable(focus)) {
                    keyboardTarget_ = focus;
                    return;
                }
                if (!focus) keyboardTarget_.clear();
            });
        }
    } else if (event->type() == QEvent::Destroy) {
        if (watched == keyboardTarget_.data()) keyboardTarget_.clear();
    }
    return QObject::eventFilter(watched, event);
}
void SystemTools::clearKeyboardTarget() {
    // P1-10：QML 的权威清理入口（键盘隐藏、页面切换、关闭视图时调用）。
    // 放在这里而不是靠 FocusOut 自动清，是因为 FocusOut 分不清「用户点到了
    // 浮层键盘」和「用户切走了页面」（见头文件注释）。
    keyboardTarget_.clear();
}
void SystemTools::captureKeyboardTargetItem(QObject *target) {
    if (target) keyboardTarget_ = target;
}
void SystemTools::captureKeyboardTarget() {
    // 浮层键盘显示时由 QML 调用（qml/FloatingKeyboard.qml 的 onVisibleChanged）。
    // 只在当前焦点确实是文本输入控件时才更新目标：焦点落在键盘按钮上时
    // （qml/StatusDock.qml 的 IconButton 是 Qt.StrongFocus）保持上一次有效目标，
    // 否则键盘会「记住」按钮本身，按键全部丢失。
    QObject *focus = QGuiApplication::focusObject();
    if (acceptsTextInput(focus) && keyboardTargetUsable(focus)) {
        keyboardTarget_ = focus;
        return;
    }
    // 焦点不在文本控件上：缓存的旧目标仍可用就继续用它（用户从输入框点到
    // 键盘按钮的正常路径）；不可用则清掉，避免向已销毁/已隐藏的输入框投递。
    if (!keyboardTargetUsable(keyboardTarget_.data())) keyboardTarget_.clear();
}
void SystemTools::keyboardCommit(const QString &text) {
    // P1-10：空目标直接返回；目标改为按当前焦点重新解析（见 pickKeyboardTarget）。
    if (text.isEmpty()) return;
    QObject *target = pickKeyboardTarget(&keyboardTarget_);
    if (!target) return;
    QInputMethodEvent event;
    event.setCommitString(text);
    QCoreApplication::sendEvent(target, &event);
}
void SystemTools::keyboardBackspace() {
    QObject *target = pickKeyboardTarget(&keyboardTarget_);
    if (!target) return;
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    QCoreApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Backspace, Qt::NoModifier);
    QCoreApplication::sendEvent(target, &release);
}
void SystemTools::keyboardReturn() {
    QObject *target = pickKeyboardTarget(&keyboardTarget_);
    if (!target) return;
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
    QCoreApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
    QCoreApplication::sendEvent(target, &release);
}
void SystemTools::ensurePinyinDictionaries() const {
    if (dictionariesLoaded_ || dictionariesLoading_) return;
    const_cast<SystemTools *>(this)->loadPinyinDictionaries();
}

void SystemTools::loadPinyinDictionaries() {
    if (dictionariesLoaded_ || dictionariesLoading_) return;
    dictionariesLoading_ = true;
    // 解析线程只读 qrc 资源、不碰成员；结果经队列回投 GUI 线程再 swap。
    try {
        pinyinThread_ = std::thread([this] {
            // 单核 A53 上和启动/首帧抢 CPU 会把开机动画拖慢：解析线程降一档优先级，
            // 让 GUI 线程先跑完启动链。（Linux 专属；其它平台忽略失败。）
#ifdef Q_OS_LINUX
            setpriority(PRIO_PROCESS, 0, 10);
#endif
            auto parsed = parsePinyinDictionaries(pinyinAbort_);
            if (pinyinAbort_) return;
            QMetaObject::invokeMethod(this, [this, parsed]() mutable {
                applyPinyinDictionaries(std::move(parsed));
            }, Qt::QueuedConnection);
        });
    } catch (...) {
        // 起线程失败（资源耗尽）时不留下永久的“加载中”，下次调用再试。
        dictionariesLoading_ = false;
    }
}

void SystemTools::applyPinyinDictionaries(PinyinDictionaries data) {
    characterPinyin_.swap(data.characters);
    phrasePinyin_.swap(data.phrases);
    // 简拼索引同样是解析线程产出、这里一次性 swap，查询期只读。
    abbrPinyin_.swap(data.abbrs);
    // 前缀索引只在 GUI 线程建一次：QHash::keys() 无序，排好序 lower_bound 才有意义。
    phraseKeys_ = phrasePinyin_.keys();
    std::sort(phraseKeys_.begin(), phraseKeys_.end());
    candidateCache_.clear();
    candidateCacheOrder_.clear();
    dictionariesLoading_ = false;
    dictionariesLoaded_ = true;
}

SystemTools::PinyinDictionaries SystemTools::parsePinyinDictionaries(const std::atomic<bool> &abort) {
    PinyinDictionaries result;
    QHash<QString,int> frequencies;
    QFile frequencyFile(QStringLiteral(":/pinyin/jieba-dict.txt"));
    if(frequencyFile.open(QIODevice::ReadOnly|QIODevice::Text)) {
        QTextStream stream(&frequencyFile);
        while(!stream.atEnd()) {
            if(abort.load(std::memory_order_relaxed))return {};
            const auto fields=stream.readLine().split(QLatin1Char(' '));
            if(fields.size()>1)frequencies.insert(fields[0],fields[1].toInt());
        }
    }
    // abbrIndex 为空时（单字词典）不建简拼索引；phrases.tsv 第 4 列缺失时自然也为空。
    auto parse = [&abort](const QString &resource, auto &index, bool phraseTable,
                          QHash<QString, QVector<PinyinCandidate>> *abbrIndex) {
        QFile file(resource);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return;
        QTextStream stream(&file);
        while (!stream.atEnd()) {
            if(abort.load(std::memory_order_relaxed))return;
            const auto line = stream.readLine();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QStringLiteral("---")) || line == QStringLiteral("...")) continue;
            const auto columns = line.split(QLatin1Char('\t'));
            if (columns.size() < 2) continue;
            const auto code = columns[phraseTable ? 0 : 1].trimmed().toLower();
            // 正则编译很贵：词典有数万行，若每行都构造 QRegularExpression，
            // 启动会卡 60-90 秒（pcre2 compile 占满单核）。提到循环外只编译一次。
            static const QRegularExpression codePattern(QStringLiteral("^[a-zv]+$"));
            if (code.isEmpty() || !codePattern.match(code).hasMatch()) continue;
            const auto word = columns[phraseTable ? 1 : 0].trimmed();
            if (word.isEmpty()) continue;
            bool ok = false;
            const int weight = columns.size() > 2 ? columns[2].toInt(&ok) : 0;
            auto &values = index[code];
            values.append({word, ok ? weight : 0});
            // 第 4 列是逐音节首字母串（可空）：旧 3 列文件没有这一列，整张表就为空。
            if (abbrIndex && columns.size() > 3) {
                const auto abbr = columns[3].trimmed().toLower();
                static const QRegularExpression abbrPattern(QStringLiteral("^[a-z]+$"));
                if (!abbr.isEmpty() && abbrPattern.match(abbr).hasMatch())
                    (*abbrIndex)[abbr].append({word, ok ? weight : 0});
            }
        }
    };
    parse(QStringLiteral(":/pinyin/pinyin_simp.dict.yaml"), result.characters, false, nullptr);
    parse(QStringLiteral(":/pinyin/phrases.tsv"), result.phrases, true, &result.abbrs);
    if(abort.load(std::memory_order_relaxed))return {};
    for(auto it=result.phrases.begin();it!=result.phrases.end();++it) {
        if(abort.load(std::memory_order_relaxed))return {};
        for(auto &candidate:it.value())candidate.weight=qMax(1,frequencies.value(candidate.word,1));
    }
    // 简拼没有语言模型，纯词频会让「年会」压过「你好」（jieba 里前者更常见）。
    // 给一小撮日常高频词一个固定先验，等以后接上真正的语言模型再删。
    static const QSet<QString> abbrPrior = {
        QStringLiteral("你好"), QStringLiteral("谢谢"), QStringLiteral("我们"), QStringLiteral("你们"),
        QStringLiteral("他们"), QStringLiteral("什么"), QStringLiteral("怎么"), QStringLiteral("可以"),
        QStringLiteral("没有"), QStringLiteral("知道"), QStringLiteral("现在"), QStringLiteral("今天"),
        QStringLiteral("明天"), QStringLiteral("昨天"), QStringLiteral("中国"), QStringLiteral("时候"),
        QStringLiteral("因为"), QStringLiteral("所以"), QStringLiteral("但是"), QStringLiteral("如果"),
        QStringLiteral("这个"), QStringLiteral("那个"), QStringLiteral("学校"), QStringLiteral("工作")};
    for(auto it=result.abbrs.begin();it!=result.abbrs.end();++it) {
        if(abort.load(std::memory_order_relaxed))return {};
        for(auto &candidate:it.value()) {
            candidate.weight=qMax(1,frequencies.value(candidate.word,1));
            if(abbrPrior.contains(candidate.word))candidate.weight*=6;
        }
    }
    for(auto it=result.characters.begin();it!=result.characters.end();++it) {
        if(abort.load(std::memory_order_relaxed))return {};
        for(auto &candidate:it.value())if(frequencies.contains(candidate.word))candidate.weight=frequencies.value(candidate.word);
    }
    // 34.9 万条的词频表到这里已经用完：立刻释放，别让它活到函数返回（峰值 ~25MB）。
    frequencies.clear();
    frequencies.squeeze();
    for (auto *index : {&result.characters, &result.phrases}) {
        for (auto it=index->begin();it!=index->end();++it) {
            if(abort.load(std::memory_order_relaxed))return {};
            std::stable_sort(it->begin(),it->end(),[](const PinyinCandidate &a,const PinyinCandidate &b){return a.weight>b.weight;});
            if(it->size()>64)it->resize(64);
        }
    }
    // 简拼每个键最多 24 条：一张 abbr 键能对上几十个同音词，全留会把查询期的内存撑大。
    for (auto it=result.abbrs.begin();it!=result.abbrs.end();++it) {
        if(abort.load(std::memory_order_relaxed))return {};
        std::stable_sort(it->begin(),it->end(),[](const PinyinCandidate &a,const PinyinCandidate &b){return a.weight>b.weight;});
        if(it->size()>24)it->resize(24);
    }
    return result;
}
// 输入串与词频 key 共用同一套归一化，否则记录下来的 key 永远命中不了打分。
QString SystemTools::normalizePinyinCode(const QString &input) {
    QString code = input.toLower();
    code.remove(QLatin1Char('\''));
    code.replace(QChar(0x00fc), QLatin1Char('v'));
    return code;
}
// 模糊音表：只折叠词首声母与词尾韵母，避免把韵尾 n 也变成 l（"an" 不能折成 "al"）。
// 静态表，进程内只构造一次；7 条固定项，没有上限问题。
static QString foldFuzzySyllable(const QString &syllable) {
    static const QHash<QString,QString> fuzzySyllable_{
        {QStringLiteral("zh"),QStringLiteral("z")},
        {QStringLiteral("ch"),QStringLiteral("c")},
        {QStringLiteral("sh"),QStringLiteral("s")},
        {QStringLiteral("n"),QStringLiteral("l")},
        {QStringLiteral("ang"),QStringLiteral("an")},
        {QStringLiteral("eng"),QStringLiteral("en")},
        {QStringLiteral("ing"),QStringLiteral("in")},
    };
    QString out=syllable;
    for (const auto &initial : {QStringLiteral("zh"),QStringLiteral("ch"),QStringLiteral("sh")}) {
        if (!out.startsWith(initial)) continue;
        out.replace(0, 2, fuzzySyllable_.value(initial));
        break;
    }
    if (out.startsWith(QLatin1Char('n'))) out.replace(0, 1, fuzzySyllable_.value(QStringLiteral("n")));
    for (const auto &final : {QStringLiteral("ang"),QStringLiteral("eng"),QStringLiteral("ing")}) {
        if (!out.endsWith(final)) continue;
        out.chop(3);
        out += fuzzySyllable_.value(final);
        break;
    }
    return out;
}
static constexpr int kMaxImeUsageEntries = 20000;
// imePair/ 回读上限：一张表通常只有几百条，5000 条足够覆盖最近使用；
// 这是 QHash（无序），超出就是"能读到多少算多少"，截断不影响正确性。
static constexpr int kMaxImePairEntries = 5000;
void SystemTools::ensureImeUsageCache() const {
    if (imeUsageCacheReady_) return;
    imeUsageCacheReady_ = true;
    // 一次性预读，之后每键打分不再查 QSettings（原来每个完整候选查一次盘）。
    static const QString usagePrefix = QStringLiteral("imeUsage/");
    static const QString pairPrefix = QStringLiteral("imePair/");
    const auto keys = settings_.allKeys();
    for (const auto &key : keys) {
        if (key.startsWith(usagePrefix)) {
            if (imeUsageCache_.size() < kMaxImeUsageEntries)
                imeUsageCache_.insert(key.mid(usagePrefix.size()), settings_.value(key).toInt());
        } else if (key.startsWith(pairPrefix)) {
            if (imePairCache_.size() < kMaxImePairEntries)
                imePairCache_.insert(key.mid(pairPrefix.size()), settings_.value(key).toInt());
        }
    }
    // 上一词跨会话恢复：否则重启后前几个词永远拿不到配对加分。
    lastCommittedWord_ = settings_.value(QStringLiteral("ime/lastWord")).toString();
}
static constexpr int kMaxUserWordsPerCode = 5;
static constexpr int kMaxUserCodes = 2000;
void SystemTools::ensureImeUserCache() const {
    if (imeUserCacheReady_) return;
    imeUserCacheReady_ = true;
    static const QString prefix = QStringLiteral("imeUser/");
    for (const auto &key : settings_.allKeys()) {
        if (!key.startsWith(prefix) || imeUserCache_.size() >= kMaxUserCodes) continue;
        const auto words = settings_.value(key).toString().split(QLatin1Char(';'), Qt::SkipEmptyParts);
        if (words.isEmpty()) continue;
        imeUserCache_.insert(key.mid(prefix.size()), words.mid(0, kMaxUserWordsPerCode));
    }
    // 淘汰顺序按持久化的写入顺序恢复；旧版本写入、没有 order 记录的按 key 字典序补在末尾。
    for (const auto &code : settings_.value(QStringLiteral("imeUserOrder")).toStringList())
        if (imeUserCache_.contains(code)) imeUserOrder_.append(code);
    for (auto it = imeUserCache_.constBegin(); it != imeUserCache_.constEnd(); ++it)
        if (!imeUserOrder_.contains(it.key())) imeUserOrder_.append(it.key());
}
void SystemTools::learnUserWord(const QString &code, const QString &word) {
    if (code.isEmpty() || word.isEmpty()) return;
    // 词典还没就绪时无法判断"这个词词典里有没有"，宁可不学，避免把词典词抄进用户表。
    if (!dictionariesLoaded_) return;
    // 英文/数字原文上屏（word 就是 code）不是词，不记，否则中文模式下打英文会占满用户表。
    if (word == code) return;
    ensureImeUserCache();
    // 同一个 code 的词典候选里已经有这个词，就不必再记一遍。按 code 精确查而
    // 不是建全量词集合（11 万词会多占几 MB），也能学到"前缀索引才打得出"的词。
    const auto known = [&code, &word](const QHash<QString, QVector<PinyinCandidate>> &table) {
        const auto it = table.constFind(code);
        if (it == table.constEnd()) return false;
        for (const auto &candidate : it.value())
            if (candidate.word == word) return true;
        return false;
    };
    if (known(characterPinyin_) || known(phrasePinyin_) || known(abbrPinyin_)) return;
    auto &words = imeUserCache_[code];
    if (!words.contains(word)) words.append(word);
    while (words.size() > kMaxUserWordsPerCode) words.removeFirst();
    if (!imeUserOrder_.contains(code)) imeUserOrder_.append(code);
    // 全局上限：按写入顺序淘汰最旧 code（连带删掉它的 QSettings key）。
    while (imeUserOrder_.size() > kMaxUserCodes) {
        const QString oldest = imeUserOrder_.takeFirst();
        imeUserCache_.remove(oldest);
        settings_.remove(QStringLiteral("imeUser/") + oldest);
    }
    settings_.setValue(QStringLiteral("imeUser/") + code, words.join(QLatin1Char(';')));
    settings_.setValue(QStringLiteral("imeUserOrder"), imeUserOrder_);
}
// Pi 3B（单核 A53）的输入法预算：一次请求要压在 ~10ms 内，改大任何一项前先在
// 目标机上测键入延迟，否则 1024×600 的浮层键盘会掉帧。
static constexpr int kBeamWidth = 24;          // 每个 offset 保留的路径数（原 48）
static constexpr int kSyllableCandidates = 16; // 单音节最多展开的候选（原 32）
static constexpr int kBucketLimit = 4000;      // 单个 offset 桶的硬上限，超出按分数裁剪
static constexpr int kMaxCandidates = 60;      // 返回给 QML 的候选数（原 120）
static constexpr int kMaxCandidateCache = 32;  // 候选缓存条数（原 64）
QStringList SystemTools::pinyinCandidates(const QString &input) const {
    const QString code=normalizePinyinCode(input);
    if (code.isEmpty() || code.size() > 32) return {};
    // 只缓存词典已就绪的结果：否则会把"加载中"的空表钉死一分钟。
    if (dictionariesLoaded_) {
        const auto cached=candidateCache_.constFind(code);
        if (cached!=candidateCache_.constEnd()) return cached.value();
    }
    ensurePinyinDictionaries();
    ensureImeUsageCache();
    ensureImeUserCache();
    const QString usagePrefix=code+QLatin1Char('/');
    struct Path { QString text; double score; };
    QVector<QVector<Path>> lattice(code.size()+1);lattice[0].append({{},0});
    for(int offset=0;offset<code.size();++offset) {
        auto &paths=lattice[offset];
        std::stable_sort(paths.begin(),paths.end(),[](const Path &a,const Path &b){return a.score>b.score;});
        if(paths.size()>kBeamWidth)paths.resize(kBeamWidth);
        for(int length=1;length<=qMin(24,code.size()-offset);++length) {
            const auto syllable=code.mid(offset,length);
            // A53 是顺序小核：避免为每个音节把整张候选表拷贝进临时
            // QVector（value() 返回副本，再 += 追加）。这里只取指针，
            // 按"词表优先、最多 16 个"的语义遍历。
            const auto phraseIt=phrasePinyin_.constFind(syllable);
            const auto characterIt=characterPinyin_.constFind(syllable);
            const QVector<PinyinCandidate> *phraseList=phraseIt!=phrasePinyin_.constEnd()?&phraseIt.value():nullptr;
            const QVector<PinyinCandidate> *characterList=characterIt!=characterPinyin_.constEnd()?&characterIt.value():nullptr;
            if (!phraseList && !characterList) {
                // 模糊音只做未命中兜底：精确有的音节顺序不受影响，这里再折一次查。
                const auto folded=foldFuzzySyllable(syllable);
                if (folded != syllable) {
                    const auto fuzzyPhrase=phrasePinyin_.constFind(folded);
                    const auto fuzzyCharacter=characterPinyin_.constFind(folded);
                    if (fuzzyPhrase!=phrasePinyin_.constEnd())phraseList=&fuzzyPhrase.value();
                    if (fuzzyCharacter!=characterPinyin_.constEnd())characterList=&fuzzyCharacter.value();
                }
            }
            auto &bucket=lattice[offset+length];
            // 追加前先裁：24 长度 × 16 候选 × beam 24 路径能把桶撑到几十万条，
            // 排序就吃掉整个帧预算。
            if(bucket.size()>kBucketLimit) {
                std::stable_sort(bucket.begin(),bucket.end(),[](const Path &a,const Path &b){return a.score>b.score;});
                bucket.resize(kBucketLimit);
            }
            for(const auto &path:paths) {
                int taken=0;
                for(const auto *list:{phraseList,characterList}) {
                    if(!list)continue;
                    for(const auto &candidate:*list) {
                        if(taken>=kSyllableCandidates)break;
                        ++taken;
                        bucket.append({path.text+candidate.word,path.score+std::log(double(candidate.weight)+1.0)-std::log(60101967.0)});
                    }
                }
            }
        }
    }
    auto complete=lattice.last();
    // 轻量上下文启发式，不是语言模型。
    const bool hasPrevious=!lastCommittedWord_.isEmpty();
    const QChar previousTail=hasPrevious?lastCommittedWord_.back():QChar();
    const QString pairPrefix=lastCommittedWord_+QLatin1Char('/');
    for(auto &path:complete) {
        path.score+=std::log1p(imeUsageCache_.value(usagePrefix+path.text))*2.0;
        if(!hasPrevious||path.text.isEmpty())continue;
        // 配对加分不再要求顶真：正常接续（"今天/天气"）同样有共现计数；
        // 顶真（候选首字 = 上一词末字）再多给一点。
        const double boost=path.text.front()==previousTail?1.5:1.0;
        path.score+=std::log1p(imePairCache_.value(pairPrefix+path.text))*boost;
    }
    if(complete.isEmpty() && code.size()>1) {
        // 前缀索引：lower_bound 定位到第一个 >= code 的 key，顺序扫到不再匹配为止。
        const auto begin=std::lower_bound(phraseKeys_.constBegin(),phraseKeys_.constEnd(),code);
        for(auto key=begin;key!=phraseKeys_.constEnd()&&key->startsWith(code);++key) {
            const auto list=phrasePinyin_.constFind(*key);
            if(list==phrasePinyin_.constEnd())continue;
            for(const auto &candidate:list.value())complete.append({candidate.word,std::log(double(candidate.weight)+1)-key->size()*0.1});
        }
    }
    std::sort(complete.begin(), complete.end(), [](const Path &a, const Path &b) { return a.score > b.score; });
    QStringList result;
    QSet<QString> unique;
    // 用户自造词排在最前：用户亲手选过的词比词典排序更贴近他的用法。
    const auto userWords=imeUserCache_.constFind(code);
    if (userWords!=imeUserCache_.constEnd()) {
        for (const auto &word : userWords.value()) {
            if (unique.contains(word)) continue;
            unique.insert(word); result.append(word);
            if (result.size() >= kMaxCandidates) break;
        }
    }
    for (const auto &path : complete) {
        if (unique.contains(path.text)) continue;
        unique.insert(path.text); result.append(path.text);
        if (result.size() >= kMaxCandidates) break;
    }
    // 简拼兜底：纯小写字母、精确候选不足 8 条时，拿首字母串的表补在后面
    // （0.8 的折扣权重：能选中，但排在精确候选之后）。abbr 表内已按词频降序。
    if (complete.size() < 8 && result.size() < kMaxCandidates) {
        static const QRegularExpression lettersOnly(QStringLiteral("^[a-z]+$"));
        if (lettersOnly.match(code).hasMatch()) {
            const auto abbrIt=abbrPinyin_.constFind(code);
            if (abbrIt!=abbrPinyin_.constEnd()) {
                for (const auto &candidate : abbrIt.value()) {
                    if (unique.contains(candidate.word)) continue;
                    unique.insert(candidate.word); result.append(candidate.word);
                    if (result.size() >= kMaxCandidates) break;
                }
            }
        }
    }
    // 中文模式下打英文/数字：没有候选就把原文上屏，别显示"无候选"。
    if (result.isEmpty()) {
        static const QRegularExpression plainCode(QStringLiteral("^[a-z0-9]+$"));
        if (plainCode.match(code).hasMatch()) result.append(code);
    }
    if (dictionariesLoaded_) {
        while (!candidateCacheOrder_.isEmpty() && candidateCache_.size() >= kMaxCandidateCache)
            candidateCache_.remove(candidateCacheOrder_.takeFirst());
        candidateCache_.insert(code, result);
        candidateCacheOrder_.append(code);
    }
    return result;
}
void SystemTools::recordPinyinSelection(const QString &code,const QString &word) {
    if(code.isEmpty()||word.isEmpty())return;
    ensureImeUsageCache();
    const QString normalized=normalizePinyinCode(code);
    const QString usageKey=normalized+QLatin1Char('/')+word;
    const int count=qMin(10000,imeUsageCache_.value(usageKey)+1);
    if (imeUsageCache_.contains(usageKey) || imeUsageCache_.size() < kMaxImeUsageEntries)
        imeUsageCache_.insert(usageKey, count);
    settings_.setValue("imeUsage/"+normalized+"/"+word, count);
    // 轻量上下文启发式，不是语言模型：只累计相邻两词共现次数（接续/顶真靠它加分）。
    // 启动时由 ensureImeUsageCache() 回读 imePair/*（上限 5000 条）。
    if (!lastCommittedWord_.isEmpty() && lastCommittedWord_ != word) {
        const QString pairKey=lastCommittedWord_+QLatin1Char('/')+word;
        const int pairCount=qMin(10000,imePairCache_.value(pairKey)+1);
        if (imePairCache_.contains(pairKey) || imePairCache_.size() < kMaxImePairEntries)
            imePairCache_.insert(pairKey, pairCount);
        settings_.setValue("imePair/"+lastCommittedWord_+"/"+word, pairCount);
    }
    // 词典里没有这个词就自动记住，下次同 code 直接排在候选最前面。
    learnUserWord(normalized, word);
    lastCommittedWord_ = word;
    settings_.setValue(QStringLiteral("ime/lastWord"), word);
    // 新词频/上下文会改变排序：整体清空比按前缀失效简单，候选表上限也只有 32 串。
    candidateCache_.clear();
    candidateCacheOrder_.clear();
    if (!settingsSyncTimer_.isActive()) settingsSyncTimer_.start();
}
QString SystemTools::filesRoot() const {
    // Start the file application at the current user's home directory.
    // safePath() still rejects traversal, absolute paths and symlink escapes.
    return QDir::homePath();
}
SystemTools::~SystemTools() {
    // 选词落盘是 300ms 防抖的：退出时补一次 sync，别丢掉最后一次提交。
    settingsSyncTimer_.stop();
    settings_.sync();
    // 词典解析线程只读 qrc；先置 abort 再 join，退出时不必等满一轮解析（Pi 上数秒）。
    pinyinAbort_ = true;
    if (pinyinThread_.joinable()) pinyinThread_.join();
    pendingSpeech_.clear(); speechTimeout_.stop();
    if (speechSound_ != nullptr) speechSound_->stop();
    if (!speechWavePath_.isEmpty()) QFile::remove(speechWavePath_);
    speechProcess_.disconnect(this);
    if (speechProcess_.state()!=QProcess::NotRunning) {
        speechProcess_.kill(); speechProcess_.waitForFinished(1000);
    }
    // nmcli helpers are asynchronous children. Kill and reap them before the
    // QObject base destructor deletes QProcess children; otherwise a quick
    // window/application exit can leave "QProcess destroyed while running"
    // warnings and a short-lived background NetworkManager operation.
    const auto processes = findChildren<QProcess *>();
    for (auto *process : processes) {
        QObject::disconnect(process, nullptr, this, nullptr);
        if (process->state() == QProcess::NotRunning) continue;
        process->terminate();
        if (!process->waitForFinished(500)) {
            process->kill();
            process->waitForFinished(1500);
        }
    }
    // If this process created the AP solely to satisfy session leases, close
    // it on graceful application shutdown. A pre-existing or user-pinned AP is
    // never touched here. The profile remains autoconnect=no for crash/reboot
    // recovery, so an unclean exit cannot make NetworkManager start it at boot.
    if (hotspotOpenedByTerminal_ && !hotspotUserPinned_ && hotspotLeases_.isEmpty()) {
        QProcess cleanup;
        if (qEnvironmentVariableIntValue("ORANGE_PI_HOTSPOT_SUDO") == 1)
            cleanup.start("sudo", {"-n", "/usr/bin/nmcli", "--wait", "5", "connection", "down", "pi-module-ap"});
        else
            cleanup.start("nmcli", {"--wait", "5", "connection", "down", "pi-module-ap"});
        if (!cleanup.waitForStarted(1000)) return;
        if (!cleanup.waitForFinished(6000)) { cleanup.kill(); cleanup.waitForFinished(1000); }
        else if (cleanup.exitStatus() == QProcess::NormalExit && cleanup.exitCode() == 0)
            setHotspotOwnershipMarker(false);
    }
}
QUrl SystemTools::monochromeIcon(const QString &name, bool white) const {
    static QHash<QString,QUrl> cache;
    static const QRegularExpression valid("^[a-z0-9_]+$");
    const auto icon=valid.match(name).hasMatch()?name:QString("extension");
    const auto key=icon+(white?"/white":"/black");
    if(cache.contains(key))return cache.value(key);
    // 设置页换成了 Lucide 线性图标，放在独立目录，用 s_ 前缀区分，避免覆盖全局 Material 资源。
    const bool settingsGlyph=icon.startsWith(QLatin1String("s_"));
    const QString base=settingsGlyph?QStringLiteral(":/icons/settings/"):QStringLiteral(":/icons/material/");
    QFile file(base+"light/"+icon+".svg");
    if(!file.exists())file.setFileName(base+"dark/"+icon+".svg");
    if(!file.exists())file.setFileName(base+"light/"+(settingsGlyph?QStringLiteral("s_info"):QStringLiteral("extension"))+".svg");
    if(!file.open(QIODevice::ReadOnly))return {};
    QString svg=QString::fromUtf8(file.readAll());
    static const QRegularExpression paint("(fill|stroke)=\"#[0-9a-fA-F]{3,8}\"");
    svg.replace(paint,QString("\\1=\"%1\"").arg(white?"#ffffff":"#000000"));
    const QUrl source(QString("data:image/svg+xml;base64,")+QString::fromLatin1(svg.toUtf8().toBase64()));
    cache.insert(key,source);return source;
}
QUrl SystemTools::tintedIcon(const QString &name, const QColor &color) const {
    if(!color.isValid())return monochromeIcon(name,true);
    static QHash<QString,QUrl> cache;
    static const QRegularExpression valid("^[a-z0-9_]+$");
    const auto icon=valid.match(name).hasMatch()?name:QString("extension");
    const auto key=icon+"/"+color.name(QColor::HexRgb);
    if(cache.contains(key))return cache.value(key);
    // 设置页换成了 Lucide 线性图标，放在独立目录，用 s_ 前缀区分，避免覆盖全局 Material 资源。
    const bool settingsGlyph=icon.startsWith(QLatin1String("s_"));
    const QString base=settingsGlyph?QStringLiteral(":/icons/settings/"):QStringLiteral(":/icons/material/");
    QFile file(base+"light/"+icon+".svg");
    if(!file.exists())file.setFileName(base+"dark/"+icon+".svg");
    if(!file.exists())file.setFileName(base+"light/"+(settingsGlyph?QStringLiteral("s_info"):QStringLiteral("extension"))+".svg");
    if(!file.open(QIODevice::ReadOnly))return {};
    QString svg=QString::fromUtf8(file.readAll());
    static const QRegularExpression paint("(fill|stroke)=\"#[0-9a-fA-F]{3,8}\"");
    svg.replace(paint,QString("\\1=\"%1\"").arg(color.name(QColor::HexRgb)));
    const QUrl source(QString("data:image/svg+xml;base64,")+QString::fromLatin1(svg.toUtf8().toBase64()));
    cache.insert(key,source);return source;
}
QUrl SystemTools::wallpaper() const {
    const auto path=settings_.value("wallpaper").toString();
    return !path.isEmpty() && QFileInfo(path).isFile() && QFileInfo(path).isReadable() ? QUrl::fromLocalFile(path) : QUrl{};
}
bool SystemTools::setWallpaper(const QUrl &url) {
    sampledWallpaper_ = QUrl{}; wallpaperSample_ = QImage{};
    if (url.isEmpty()) { settings_.remove("wallpaper");settings_.sync();emit changed();return true; }
    if (!url.isLocalFile()) { log(i18n::t(QStringLiteral("壁纸必须是本机图片文件")));return false; }
    const auto path=QFileInfo(url.toLocalFile()).canonicalFilePath();
    QImageReader reader(path);
    const auto size=reader.size();
    if (path.isEmpty() || !reader.canRead() || !size.isValid() || qint64(size.width())*size.height()>100000000) {
        log(i18n::t(QStringLiteral("无法设置壁纸：图片无效或尺寸过大")));return false;
    }
    reader.setAutoTransform(true);
    reader.setScaledSize(size.scaled(QSize(3840,2160),Qt::KeepAspectRatio));
    if (reader.read().isNull()) { log(i18n::t(QStringLiteral("无法设置壁纸：%1")).arg(reader.errorString()));return false; }
    settings_.setValue("wallpaper",path);settings_.sync();emit changed();return true;
}
QColor SystemTools::wallpaperColor(double x, double y, double width, double height) const {
    const auto source=wallpaper();
    if (source!=sampledWallpaper_) {
        sampledWallpaper_=source;
        QImageReader reader(source.toLocalFile());reader.setAutoTransform(true);
        const auto size=reader.size();
        if(size.isValid())reader.setScaledSize(size.scaled(256,256,Qt::KeepAspectRatio));
        wallpaperSample_=source.isEmpty()?QImage{}:reader.read();
    }
    const QColor fallback("#08121f");
    if(wallpaperSample_.isNull() || width<=0 || height<=0)return fallback;
    const double scale=qMax(width/wallpaperSample_.width(),height/wallpaperSample_.height());
    const int px=qBound(0,int((x+(wallpaperSample_.width()*scale-width)/2)/scale),wallpaperSample_.width()-1);
    const int py=qBound(0,int((y+(wallpaperSample_.height()*scale-height)/2)/scale),wallpaperSample_.height()-1);
    double r=0,g=0,b=0;int count=0;
    for(int dy=-2;dy<=2;++dy)for(int dx=-2;dx<=2;++dx){
        const auto c=wallpaperSample_.pixelColor(qBound(0,px+dx,wallpaperSample_.width()-1),qBound(0,py+dy,wallpaperSample_.height()-1));
        r+=c.redF()*c.alphaF()+fallback.redF()*(1-c.alphaF());
        g+=c.greenF()*c.alphaF()+fallback.greenF()*(1-c.alphaF());
        b+=c.blueF()*c.alphaF()+fallback.blueF()*(1-c.alphaF());++count;
    }
    return QColor::fromRgbF(r/count,g/count,b/count);
}
bool SystemTools::setFileWallpaper(const QString &relative) {
    const auto path=safePath(relative);
    if (path.isEmpty()) { log(i18n::t(QStringLiteral("壁纸文件路径无效")));return false; }
    return setWallpaper(QUrl::fromLocalFile(path));
}
QString SystemTools::fileLocation(const QString &name) const {
    const auto type = name == "downloads" ? QStandardPaths::DownloadLocation : QStandardPaths::DocumentsLocation;
    const auto path = QStandardPaths::writableLocation(type);
    const auto relative = QDir(filesRoot()).relativeFilePath(path);
    return !relative.startsWith("../") && !QDir::isAbsolutePath(relative) && QFileInfo(path).isDir() ? relative : QString{};
}
bool SystemTools::createFile(const QString &relative, const QString &text) {
    const auto path = safePath(relative, true);
    const auto bytes = text.toUtf8();
    QFile file(path);
    if (path.isEmpty() || bytes.size() > 65536 || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        log(i18n::t(QStringLiteral("创建失败：路径无效或文件已存在：%1")).arg(relative)); return false;
    }
    const bool ok = file.write(bytes) == bytes.size();
    file.close();
    if (!ok) QFile::remove(path);
    log(ok ? i18n::t(QStringLiteral("已创建文件：%1")).arg(relative)
          : i18n::t(QStringLiteral("创建文件失败：%1")).arg(relative));
    return ok;
}
void SystemTools::rememberFile(const QString &relative) {
    const auto path = safePath(relative);
    if (path.isEmpty() || !QFileInfo(path).isFile()) return;
    auto recent = settings_.value("recentFiles").toStringList();
    recent.removeAll(relative); recent.prepend(relative);
    while (recent.size() > 50) recent.removeLast();
    settings_.setValue("recentFiles", recent);
}
QVariantList SystemTools::recentFiles() const {
    QVariantList result;
    for (const auto &relative : settings_.value("recentFiles").toStringList()) {
        const auto path = safePath(relative); const QFileInfo file(path);
        if (!path.isEmpty() && file.isFile())
            result.append(QVariantMap{{"name",file.fileName()},{"directory",false},{"bytes",file.size()},{"relative",relative}});
    }
    return result;
}
QString SystemTools::safePath(const QString &relative, bool creating) const {
    if (relative.startsWith("@usb/")) return removableStorage_.resolve(relative, creating);
    if (relative.isEmpty() || QDir::isAbsolutePath(relative) || relative.split('/').contains("..")) return {};
    const auto root = QFileInfo(filesRoot()).canonicalFilePath();
    QFileInfo info(filesRoot() + '/' + relative);
    if (root.isEmpty() || info.isSymLink()) return {};
    const auto path = creating && !info.exists()
        ? QFileInfo(info.absolutePath()).canonicalFilePath() + '/' + info.fileName()
        : info.canonicalFilePath();
    return path.startsWith(root + '/') ? path : QString{};
}
bool SystemTools::write(const QString &relative, const QString &text) {
    const auto path = safePath(relative, true); const auto data = text.toUtf8();
    if (path.isEmpty() || data.size() > 65536) { log(i18n::t(QStringLiteral("保存失败：路径无效或文本超过 64 KiB"))); return false; }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) { log(i18n::t(QStringLiteral("保存失败：%1")).arg(file.errorString())); return false; }
    log(i18n::t(QStringLiteral("已保存：%1")).arg(relative)); return true;
}
bool SystemTools::makeDirectory(const QString &relative) {
    const auto path = safePath(relative, true); const bool ok = !path.isEmpty() && QDir().mkdir(path);
    log(ok ? i18n::t(QStringLiteral("已创建目录：%1")).arg(relative)
          : i18n::t(QStringLiteral("创建目录失败：%1")).arg(relative)); return ok;
}
bool SystemTools::rename(const QString &from, const QString &to) {
    const auto source = safePath(from), target = safePath(to, true);
    const bool ok = !source.isEmpty() && !target.isEmpty() && !QFileInfo::exists(target) && QDir().rename(source, target);
    log(ok ? i18n::t(QStringLiteral("已重命名：%1")).arg(from)
          : i18n::t(QStringLiteral("重命名失败：%1")).arg(from)); return ok;
}
bool SystemTools::remove(const QString &relative) {
    const auto path = safePath(relative);
    const bool ok = !path.isEmpty() && (QFileInfo(path).isDir() ? QDir().rmdir(path) : QFile::remove(path));
    log(ok ? i18n::t(QStringLiteral("已删除：%1")).arg(relative)
          : i18n::t(QStringLiteral("删除失败（目录必须为空）：%1")).arg(relative)); return ok;
}
QVariantList SystemTools::files(const QString &relative) const {
    const auto path = relative.startsWith("@usb/") ? removableStorage_.resolve(relative, false, true)
        : relative.isEmpty() ? QFileInfo(filesRoot()).canonicalFilePath() : safePath(relative);
    if (path.isEmpty()) return {};
    QVariantList out;
    for (const auto &f : QDir(path).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot))
        out.append(QVariantMap{{"name",f.fileName()},{"directory",f.isDir()},{"bytes",f.size()}});
    return out;
}
QUrl SystemTools::fileUrl(const QString &relative) const {
    const auto path = safePath(relative);
    return path.isEmpty() ? QUrl{} : QUrl::fromLocalFile(path);
}
QString SystemTools::read(const QString &relative) const {
    const auto path = safePath(relative); QFile f(path);
    if (path.isEmpty() || !f.open(QIODevice::ReadOnly)) return "无法读取";
    if (f.size() > 65536) return "文件超过 64 KiB，请使用外部编辑器";
    return QString::fromUtf8(f.readAll());
}
QString SystemTools::fileDisplayPath(const QString &relative) const {
    if (relative.startsWith("@usb/")) return removableStorage_.resolve(relative, false, true);
    return filesRoot() + (relative.isEmpty() ? QString{} : '/' + relative);
}
bool SystemTools::writeRemovableText(const QString &location, const QString &text) const {
    const auto path = removableStorage_.resolve(location, true);
    if (path.isEmpty()) return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const auto bytes = text.toUtf8();
    return file.write(bytes) == bytes.size() && file.flush();
}
QVariantList SystemTools::removableBackups(const QString &id) const {
    QVariantList out;
    QString root;
    const auto devices = removableStorage_.devices();
    for (const auto &entry : devices) {
        const auto map = entry.toMap();
        if (map.value("id").toString() == id) { root = map.value("path").toString(); break; }
    }
    if (root.isEmpty()) return out;
    // 只扫根目录：用户在 U 盘上看到的备份就只有这一层，不递归翻子目录。
    const auto entries = QDir(root).entryInfoList({QStringLiteral("*.optbk")}, QDir::Files, QDir::Time);
    for (const auto &info : entries) {
        out.append(QVariantMap{{"fileName", info.fileName()},
                               {"location", "@usb/" + id + '/' + info.fileName()},
                               {"modifiedMs", info.lastModified().toMSecsSinceEpoch()},
                               {"sizeBytes", info.size()}});
    }
    return out;
}
bool SystemTools::editable(const QString &relative) const {
    const auto path = safePath(relative); if (path.isEmpty()) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) return false;
    const auto data = file.readAll();
    return !data.contains('\0') && QString::fromUtf8(data).toUtf8() == data;
}
bool SystemTools::openWithDefault(const QString &relative) {
    const auto path = safePath(relative);
    if (path.isEmpty() || !QFileInfo(path).isFile()) { log(i18n::t(QStringLiteral("无法打开：文件路径无效"))); return false; }
    const bool opened = QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    log(opened ? i18n::t(QStringLiteral("已调用系统默认应用：%1")).arg(relative)
               : i18n::t(QStringLiteral("系统默认应用打开失败：%1")).arg(relative));
    return opened;
}
QString SystemTools::network() const {
    QStringList out;
    for (auto i : QNetworkInterface::allInterfaces()) for (auto a : i.addressEntries())
        out.append(i.humanReadableName() + ": " + a.ip().toString());
    return out.join('\n');
}

// ---------------------------------------------------------------- 语音音色
namespace {
struct VoiceCatalogEntry {
    const char *id;
    const char *zh;
    const char *en;
    bool testOnly;
};
// 常驻的是微软三套；BanG Dream 六套属于测试模式（彩蛋）。
const VoiceCatalogEntry kVoiceCatalog[] = {
    {"xiaoxiao", "晓晓", "Xiaoxiao", false},
    {"yunyang",  "云扬", "Yunyang",  false},
    {"yunxi",    "云希", "Yunxi",    false},
    {"kasumi",   "香澄", "Kasumi",   true},
    {"tae",      "多惠", "Tae",      true},
    {"rimi",     "里美", "Rimi",     true},
    {"saaya",    "沙绫", "Saaya",    true},
    {"arisa",    "有咲", "Arisa",    true},
    {"aya",      "彩",   "Aya",      true},
};
bool containsHan(const QString &text) {
    for (const QChar ch : text) {
        const ushort code = ch.unicode();
        if (code >= 0x4E00 && code <= 0x9FFF) return true;
    }
    return false;
}
}
QStringList SystemTools::ttsDataRoots() const {
    QStringList roots;
    const QString override = qEnvironmentVariable("TERMINAL_TTS_ROOT");
    if (!override.isEmpty()) roots << override;
    // AppData 覆盖优先：voice-packs/<id>/units、tts/zh_dict.bin
    roots << QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString appDir = QCoreApplication::applicationDirPath();
    roots << QDir::cleanPath(appDir + "/../share/orange-pi-terminal");
    roots << QDir::cleanPath(appDir + "/../share/orange-pi-terminal/tts");
#ifdef TERMINAL_TTS_ASSET_DIR
    roots << QStringLiteral(TERMINAL_TTS_ASSET_DIR);
#endif
    roots.removeDuplicates();
    return roots;
}
QString SystemTools::voiceUnitsDir(const QString &id) const {
    for (const QString &root : ttsDataRoots()) {
        const QStringList forms{root + "/voice-packs/" + id + "/units", root + "/voices/" + id + "/units"};
        for (const QString &form : forms)
            if (QDir(form).exists()) return form;
    }
    return {};
}
QString SystemTools::voiceBankFile(const QString &id) const {
    for (const QString &root : ttsDataRoots()) {
        const QStringList forms{root + "/voice-packs/" + id + "/voice.zhvox",
                                root + "/voices/" + id + "/voice.zhvox"};
        for (const QString &form : forms)
            if (QFileInfo::exists(form)) return form;
    }
    return {};
}
QString SystemTools::englishVoiceFile() const {
    for (const QString &root : ttsDataRoots()) {
        const QString form = root + "/tts/cmu_us_slt.flitevox";
        if (QFileInfo::exists(form)) return form;
    }
    return {};
}
QString SystemTools::fliteDataDir() const {
    for (const QString &root : ttsDataRoots()) {
        if (QFileInfo::exists(root + "/tts/zh_dict.bin")) return root + "/tts";
        if (QFileInfo::exists(root + "/zh_dict.bin")) return root;
    }
    return {};
}
QString SystemTools::fliteBinary() const {
    const QString override = qEnvironmentVariable("TERMINAL_FLITE_BIN");
    if (!override.isEmpty() && QFileInfo::exists(override)) return override;
    const QString appDir = QCoreApplication::applicationDirPath();
    // 构建树里可执行文件叫 terminal_flite_zh，安装后改名 flite_zh，两个名字都要认。
    const QStringList forms{appDir + "/flite_zh", appDir + "/terminal_flite_zh",
                            appDir + "/../bin/flite_zh", appDir + "/../bin/terminal_flite_zh",
                            appDir + "/../libexec/orange-pi-terminal/flite_zh"};
    for (const QString &form : forms)
        if (QFileInfo::exists(form)) return QDir::cleanPath(form);
    return {};
}
bool SystemTools::fliteReady(const QString &id) const {
    const auto cached = voiceReadyCache_.constFind(id);
    if (cached != voiceReadyCache_.constEnd()) return cached.value();
    const bool ready = !id.isEmpty() && !fliteBinary().isEmpty() && !fliteDataDir().isEmpty()
        && (!voiceBankFile(id).isEmpty() || !voiceUnitsDir(id).isEmpty());
    voiceReadyCache_.insert(id, ready);
    return ready;
}
QVariantList SystemTools::voiceOptions() const {
    QVariantList list;
    for (const auto &entry : kVoiceCatalog) {
        const QString id = QString::fromLatin1(entry.id);
        QVariantMap row;
        row.insert("id", id);
        // 规范名固定为中文；英文界面由 QML 侧 I18n.t() 映射，列表本身不随语言重建。
        row.insert("name", QString::fromUtf8(entry.zh));
        row.insert("family", entry.testOnly ? QStringLiteral("bangdream") : QStringLiteral("microsoft"));
        row.insert("testOnly", entry.testOnly);
        row.insert("available", fliteReady(id));
        list.append(row);
    }
    return list;
}
QString SystemTools::voiceName() const { return voiceDisplayName(voiceId()); }
QString SystemTools::voiceDisplayName(const QString &id) const {
    for (const auto &entry : kVoiceCatalog) {
        if (id == QLatin1String(entry.id)) return QString::fromUtf8(entry.zh);
    }
    return id;
}
bool SystemTools::voiceAvailable(const QString &id) const { return fliteReady(id); }
void SystemTools::setVoice(const QString &id) {
    if (!fliteReady(id)) { log(i18n::t(QStringLiteral("语音音色不可用：%1")).arg(id)); return; }
    if (voiceId() == id) return;
    settings_.setValue("ttsVoice", id);
    settings_.sync();
    log(i18n::t(QStringLiteral("语音播报已切换到 %1")).arg(voiceDisplayName(id)));
    emit voiceChanged();
}
void SystemTools::setVoiceTestMode(bool enabled) {
    if (voiceTestMode() == enabled) return;
    settings_.setValue("ttsVoiceTestMode", enabled);
    if (!enabled) {
        for (const auto &entry : kVoiceCatalog) {
            if (entry.testOnly && voiceId() == QLatin1String(entry.id)) {
                settings_.setValue("ttsVoice", QStringLiteral("xiaoxiao"));
                break;
            }
        }
    }
    settings_.sync();
    log(enabled ? i18n::t(QStringLiteral("已开启语音播报测试模式"))
                : i18n::t(QStringLiteral("已关闭语音播报测试模式")));
    emit voiceChanged();
}
void SystemTools::speakWithVoice(const QString &text, const QString &id) {
    if (!settings_.value("speech", true).toBool()) return;
    const QString trimmed = truncateForSpeech(text);
    if (trimmed.trimmed().isEmpty()) return;
    if (!fliteReady(id)) { log(i18n::t(QStringLiteral("语音音色不可用：%1")).arg(id)); return; }
    if (speechProcess_.state() != QProcess::NotRunning) {
        // 连续播报时不要在主线程等旧进程退出；kill 后由 finished 信号收尾。
        speechProcess_.kill();
    }
    if (speechSound_ != nullptr) speechSound_->stop();
    pendingSpeech_.clear();
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("FLITECN_DATA"), fliteDataDir());
    const QString enVoice = englishVoiceFile();
    if (!enVoice.isEmpty()) environment.insert(QStringLiteral("FLITECN_EN_VOICE"), enVoice);
    const QString bank = voiceBankFile(id);
    if (!bank.isEmpty()) {
        environment.insert(QStringLiteral("FLITECN_BANK"), bank);
    } else {
        environment.insert(QStringLiteral("FLITECN_UNITS"), voiceUnitsDir(id));
        const QString fallback = voiceUnitsDir(QStringLiteral("xiaoxiao"));
        if (!fallback.isEmpty()) environment.insert(QStringLiteral("FLITECN_FALLBACK"), fallback);
    }
    speechProcess_.setProcessEnvironment(environment);
    if (!speechWavePath_.isEmpty()) QFile::remove(speechWavePath_);
    speechWavePath_ = QDir(QDir::tempPath()).filePath(
        QStringLiteral("terminal-speech-%1.wav").arg(++speechSerial_));
    speechEngine_ = SpeechFlite;
    setSpeechActive(true);
    speechTimeout_.start();
    speechProcess_.start(fliteBinary(), {QStringLiteral("-o"), speechWavePath_,
                                         QStringLiteral("-t"), trimmed});
}
void SystemTools::previewVoice(const QString &id) {
    speakWithVoice(i18n::t(QStringLiteral("你好，这是当前音色试听效果。")), id);
}
bool SystemTools::speechReady() const { return fliteReady(voiceId()); }

bool SystemTools::speak(const QString &s) {
    if (!settings_.value("speech",true).toBool() || s.trimmed().isEmpty()) return false;
    const QString text = truncateForSpeech(s);
    if ((containsHan(text) || !englishVoiceFile().isEmpty()) && fliteReady(voiceId())) {
        pendingSpeech_ = text; startPendingSpeech(); return true;
    }
    if (!speechProgram_.isEmpty()) { pendingSpeech_ = text; startPendingSpeech(); return true; }
    if (qtChineseVoice_) {
        setSpeechActive(true);
        speech_.say(text);
        if (speech_.state() == QTextToSpeech::Error || speech_.state() == QTextToSpeech::Ready) setSpeechActive(false);
        return true;
    }
    log(i18n::t(QStringLiteral("中文语音引擎不可用：缺少 flite 音色或 espeak-ng")));
    return false;
}
void SystemTools::playSpeechWave(const QString &path) {
    if (speechSound_ == nullptr) {
        speechSound_ = new QSoundEffect(this);
        speechSound_->setVolume(1.0);
        connect(speechSound_, &QSoundEffect::playingChanged, this, [this] {
            if (speechSound_ != nullptr && !speechSound_->isPlaying()) finishSpeechAudio();
        });
        connect(speechSound_, &QSoundEffect::statusChanged, this, [this] {
            if (speechSound_ != nullptr && speechSound_->status() == QSoundEffect::Error) finishSpeechAudio();
        });
    }
    bindDefaultAudioOutput();
    // 播放期间重新计时：进程已退出，15 s 超时只用于兜底卡住的音频设备。
    speechTimeout_.start();
    speechSound_->setSource(QUrl::fromLocalFile(path));
    speechSound_->play();
}
QVariantList SystemTools::audioOutputs() const {
    QVariantList list;
    const QString current = audioOutputDevice();
    for (const auto &device : QMediaDevices::audioOutputs()) {
        QVariantMap row;
        row.insert("id", QString::fromUtf8(device.id()));
        row.insert("name", device.description());
        row.insert("selected", QString::fromUtf8(device.id()) == current);
        list.append(row);
    }
    return list;
}
static QAudioDevice resolveAudioOutput(const QString &wanted) {
    if (!wanted.isEmpty()) {
        for (const auto &device : QMediaDevices::audioOutputs()) {
            if (QString::fromUtf8(device.id()) == wanted) return device;
        }
    }
    return QMediaDevices::defaultAudioOutput();
}
QString SystemTools::audioOutputName() const {
    // 只返回设备本身的名字；"跟随系统"等文案由 QML 走 I18n 组合。
    return resolveAudioOutput(audioOutputDevice()).description();
}
void SystemTools::setAudioOutputDevice(const QString &id) {
    if (id == audioOutputDevice()) return;
    if (id.isEmpty()) settings_.remove("ttsOutputDevice");
    else settings_.setValue("ttsOutputDevice", id);
    settings_.sync();
    log(id.isEmpty() ? i18n::t(QStringLiteral("播报输出跟随系统"))
                     : i18n::t(QStringLiteral("播报输出已选择 %1")).arg(audioOutputName()));
    emit audioOutputsChanged();
}
void SystemTools::bindDefaultAudioOutput() {
    if (speechSound_ == nullptr) return;
    // 每次都重新取系统当前选择的输出：QSoundEffect 会停在首次枚举的设备上，
    // 而 PipeWire/PulseAudio 的默认 sink 会随 USB/HDMI/蓝牙插拔或用户切换而变。
    const QAudioDevice output = resolveAudioOutput(audioOutputDevice());
    if (output.isNull()) return;  // 设备切换瞬间可能为空，保留上一次绑定
    if (speechSound_->audioDevice().id() == output.id()) return;
    speechSound_->setAudioDevice(output);
    log(i18n::t(QStringLiteral("语音输出切换到 %1")).arg(output.description()));
}
void SystemTools::finishSpeechAudio() {
    if (!speechWavePath_.isEmpty()) {
        QFile::remove(speechWavePath_);
        speechWavePath_.clear();
    }
    if (!pendingSpeech_.isEmpty()) { startPendingSpeech(); return; }
    setSpeechActive(false);
}
void SystemTools::startPendingSpeech() {
    if (speechProcess_.state() != QProcess::NotRunning || pendingSpeech_.isEmpty()) return;
    if (speechSound_ != nullptr && speechSound_->isPlaying()) return;
    if (!settings_.value("speech",true).toBool()) { pendingSpeech_.clear(); return; }
    const auto text = pendingSpeech_; pendingSpeech_.clear();
    setSpeechActive(true);
    if ((containsHan(text) || !englishVoiceFile().isEmpty()) && fliteReady(voiceId())) {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("FLITECN_DATA"), fliteDataDir());
        const QString enVoice = englishVoiceFile();
        if (!enVoice.isEmpty()) environment.insert(QStringLiteral("FLITECN_EN_VOICE"), enVoice);
        const QString bank = voiceBankFile(voiceId());
        if (!bank.isEmpty()) {
            environment.insert(QStringLiteral("FLITECN_BANK"), bank);
        } else {
            environment.insert(QStringLiteral("FLITECN_UNITS"), voiceUnitsDir(voiceId()));
            const QString fallback = voiceUnitsDir(QStringLiteral("xiaoxiao"));
            if (!fallback.isEmpty()) environment.insert(QStringLiteral("FLITECN_FALLBACK"), fallback);
        }
        speechProcess_.setProcessEnvironment(environment);
        if (!speechWavePath_.isEmpty()) QFile::remove(speechWavePath_);
        speechWavePath_ = QDir(QDir::tempPath()).filePath(
            QStringLiteral("terminal-speech-%1.wav").arg(++speechSerial_));
        speechEngine_ = SpeechFlite;
        speechTimeout_.start();
        speechProcess_.start(fliteBinary(), {QStringLiteral("-o"), speechWavePath_,
                                             QStringLiteral("-t"), text});
        return;
    }
    // Debian's cmn voice enables "latin as English"; its Han dictionary may
    // emit pinyin that is then read as English. Use the Mandarin pinyin variant
    // for both Han input and dictionary expansion, with explicit UTF-8 bytes.
    speechEngine_ = SpeechEspeak;
    speechProcess_.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
    speechProcess_.start(speechProgram_, {"-v", "cmn-latn-pinyin", "-b", "1", "-s", "150", "--stdin"});
    speechProcess_.write(text.toUtf8()); speechProcess_.closeWriteChannel();
    speechTimeout_.start();
}
void SystemTools::setSpeechEnabled(bool e) {
    settings_.setValue("speech",e);
    if(!e) {
        pendingSpeech_.clear(); speech_.stop(); speechTimeout_.stop(); speechProcess_.kill();
        if (speechSound_ != nullptr) speechSound_->stop();
        if (!speechWavePath_.isEmpty()) { QFile::remove(speechWavePath_); speechWavePath_.clear(); }
        setSpeechActive(false);
    }
    emit changed();
}
void SystemTools::setSpeechNotifyEnabled(bool enabled) {
    settings_.setValue("speechNotify", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setSpeechAdviceEnabled(bool enabled) {
    settings_.setValue("speechAdvice", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setAutoAdviceSpeechEnabled(bool enabled) {
    settings_.setValue("speechAutoAdvice", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setAutoAdviceIntervalMin(int minutes) {
    settings_.setValue("speechAutoAdviceIntervalMin", qBound(1, minutes, 240));
    settings_.sync();
    emit changed();
}

void SystemTools::setAutoAdviceRisk(const QString &risk) {
    const QString bounded = (risk == QLatin1String("watch") || risk == QLatin1String("all"))
                                ? risk : QStringLiteral("alert");
    settings_.setValue("speechAutoAdviceRisk", bounded);
    settings_.sync();
    emit changed();
}

void SystemTools::setMorningDigestEnabled(bool enabled) {
    settings_.setValue("speechMorningDigest", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setCloudNightAdviceEnabled(bool enabled) {
    settings_.setValue("cloudNightAdvice", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setLockReminderSeconds(int seconds) {
    settings_.setValue("lockReminderSeconds", qBound(5, seconds, 120));
    settings_.sync();
    emit changed();
}

void SystemTools::setLockReminderEnabled(bool enabled) {
    settings_.setValue("lockReminder", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setLockReminderSpeech(bool enabled) {
    settings_.setValue("lockReminderSpeech", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setBatteryLowNotify(bool enabled) {
    settings_.setValue("batteryLowNotify", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setBatteryLowSpeech(bool enabled) {
    settings_.setValue("batteryLowSpeech", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setChargeDetectMode(const QString &mode) {
    settings_.setValue("chargeDetectMode",
                       mode == QLatin1String("crate") ? QStringLiteral("crate")
                                                      : QStringLiteral("trend"));
    settings_.sync();
    emit changed();
}

void SystemTools::setSpeechQuietHours(int startMin, int endMin) {
    settings_.setValue("speech/quietStartMin", qBound(0, startMin, 24 * 60 - 1));
    settings_.setValue("speech/quietEndMin", qBound(0, endMin, 24 * 60 - 1));
    settings_.sync();
    emit changed();
}

bool SystemTools::inSpeechQuietHours(int nowMinute) const {
    const int start = speechQuietStartMin();
    const int end = speechQuietEndMin();
    if (start == end) return false;          // 起止相同 = 不启用静音
    const int minute = qBound(0, nowMinute, 24 * 60 - 1);
    if (start < end) return minute >= start && minute < end;
    return minute >= start || minute < end;  // 跨零点
}

void SystemTools::setWeatherAutoAnnounce(bool enabled) {
    settings_.setValue("weather/autoAnnounce", enabled);
    settings_.sync();
    emit changed();
}

void SystemTools::setSpeechActive(bool active) {
    if (speechActive_ == active) return;
    speechActive_ = active;
    emit audioFocusChanged();
}
void SystemTools::setDuckMediaForSpeech(bool enabled) {
    if (duckMediaForSpeech() == enabled) return;
    settings_.setValue("duckMediaForSpeech", enabled);
    settings_.sync();
    emit audioFocusChanged();
}
void SystemTools::setInterfaceScale(double scale) { settings_.setValue("interface_scale",qBound(1.0,scale,1.5)); emit changed(); }
void SystemTools::refreshStatus() {
    auto readText=[](const QString &path) { QFile f(path); return f.open(QIODevice::ReadOnly)?QString::fromUtf8(f.readAll()).trimmed():QString{}; };
    bool online=false,wifi=false,ethernet=false;
    QString ethernetName;
    // 虚拟网卡（docker/veth/bridge/tun）类型也是 Ethernet，会把「有线已连接」
    // 误报成真；按名字前缀排除，只认物理口。
    const auto isVirtualNic=[](const QString &name) {
        static const QStringList prefixes{"veth","docker","br-","virbr","tun","tap","dummy","lo"};
        for (const auto &prefix : prefixes) if (name.startsWith(prefix)) return true;
        return false;
    };
    for (const auto &nic:QNetworkInterface::allInterfaces()) {
        if (!(nic.flags()&QNetworkInterface::IsUp) || !(nic.flags()&QNetworkInterface::IsRunning) || (nic.flags()&QNetworkInterface::IsLoopBack)) continue;
        bool addressed=false;
        for(const auto &address:nic.addressEntries()) if(!address.ip().isNull() && !address.ip().isLoopback() && !address.ip().isLinkLocal()) addressed=true;
        online=online||addressed;
        if(nic.type()==QNetworkInterface::Ieee80211) { wifi=wifi||addressed; continue; }
        if(nic.type()==QNetworkInterface::Ethernet && addressed && !ethernet && !isVirtualNic(nic.name())) {
            ethernet=true;
            ethernetName=nic.humanReadableName();
        }
    }
    int battery=-1;QString batteryState;bool externalPower=false;QString externalPowerType;
    const QDir power("/sys/class/power_supply");
    for(const auto &name:power.entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        const QString prefix=power.filePath(name)+"/";
        const auto type=readText(prefix+"type");
        if(type=="Battery" && readText(prefix+"scope")!="Device") {
            bool ok=false;const int value=readText(prefix+"capacity").toInt(&ok);
            if(ok && value>=0 && value<=100) {battery=value;batteryState=readText(prefix+"status");}
        } else if(type=="Mains" || type=="USB" || type=="USB_C" || type=="USB_PD" ||
                  type=="USB_DCP" || type=="Wireless" || type=="Dock" || type=="UPS") {
            if(readText(prefix+"online")=="1") {externalPower=true;if(externalPowerType.isEmpty())externalPowerType=type;}
        }
    }
    const QString powerMode=battery>=0?QStringLiteral("battery"):externalPower?QStringLiteral("external"):QStringLiteral("other");
    qint64 total=0,available=0;
    for(const auto &line:readText("/proc/meminfo").split('\n')) {
        const auto parts=line.simplified().split(' ');
        if(parts.size()<2) continue;
        if(parts[0]=="MemTotal:") total=parts[1].toLongLong();
        if(parts[0]=="MemAvailable:") available=parts[1].toLongLong();
    }
    QStorageInfo storage(filesRoot());
    const auto bluetoothState=bluetooth_.isValid()?bluetooth_.hostMode():QBluetoothLocalDevice::HostPoweredOff;
    const QVariantMap nextStatus{
        {"networkOnline",online},{"wifiConnected",wifi},
        {"ethernetConnected",ethernet},{"ethernetInterface",ethernetName},
        {"hotspotActive",hotspotActive_},{"hotspotKnown",hotspotKnown_},
        {"networkLabel",wifi?"Wi-Fi 已连接":online?"网络接口已连接":"网络未连接"},
        {"bluetoothAvailable",bluetooth_.isValid()},
        {"bluetoothOn",bluetooth_.isValid() && bluetoothState!=QBluetoothLocalDevice::HostPoweredOff},
        {"batteryPresent",battery>=0},{"batteryPercent",battery},{"batteryState",batteryState},
        {"externalPower",externalPower},{"externalPowerType",externalPowerType},{"powerMode",powerMode},
        {"memoryLabel",total>0?QString("%1 / %2 GiB").arg((total-available)/1048576.0,0,'f',1).arg(total/1048576.0,0,'f',1):QString("未检测到")},
        {"storageLabel",storage.isValid()?QString("可用 %1 GiB").arg(storage.bytesAvailable()/1073741824.0,0,'f',1):QString("未检测到")}};

    // 分组比较：这个函数每 5 秒跑一次。旧实现无论有没有变化都 emit changed()，
    // QML 里所有挂 changed 的绑定（含整个 deviceStatus map）全量重算，是设置页
    // 5 秒一次可感知卡顿的来源之一。现在只有真的变了的组才发信号；
    // changed() 仍然保留（deviceStatus 等 Q_PROPERTY 挂的是它），但也只在
    // 至少一组变化时才发。
    const auto groupChanged=[this,&nextStatus](const QStringList &keys) {
        if (deviceStatus_.isEmpty()) return true;
        for (const auto &key:keys) if (deviceStatus_.value(key)!=nextStatus.value(key)) return true;
        return false;
    };
    const bool networkDiff=groupChanged({"networkOnline","wifiConnected","ethernetConnected",
        "ethernetInterface","hotspotActive","hotspotKnown","networkLabel"});
    const bool powerDiff=groupChanged({"batteryPresent","batteryPercent","batteryState",
        "externalPower","externalPowerType","powerMode"});
    const bool memoryDiff=groupChanged({"memoryLabel"});
    const bool storageDiff=groupChanged({"storageLabel"});
    const bool bluetoothDiff=groupChanged({"bluetoothAvailable","bluetoothOn"});
    const bool anyDiff=networkDiff||powerDiff||memoryDiff||storageDiff||bluetoothDiff;

    deviceStatus_=nextStatus;
    if (networkDiff) emit networkChanged();
    if (powerDiff) emit powerChanged();
    if (memoryDiff) emit memoryChanged();
    if (storageDiff) emit storageChanged();
    if (bluetoothDiff) emit bluetoothChanged();
    if (anyDiff) emit changed();
    if (!hotspotBusy_ && !hotspotQueryBusy_) queryHotspot();
}
void SystemTools::setBluetoothEnabled(bool enabled) {
    if(!bluetooth_.isValid()) {log(i18n::t(QStringLiteral("未检测到蓝牙适配器")));return;}
    if(enabled) bluetooth_.powerOn();else bluetooth_.setHostMode(QBluetoothLocalDevice::HostPoweredOff);
    log(enabled?i18n::t(QStringLiteral("已请求开启蓝牙")):i18n::t(QStringLiteral("已请求关闭蓝牙")));
    QTimer::singleShot(300,this,&SystemTools::refreshStatus);
}
void SystemTools::remember(const QString &url) {
    auto list = bookmarks(); if (!list.contains(url) && list.size() < 100) { list.append(url); settings_.setValue("bookmarks",list); }
    emit changed();
}
void SystemTools::removeBookmark(const QString &url) {
    auto list=bookmarks();
    list.removeAll(url);
    settings_.setValue("bookmarks",list);
    settings_.sync();
    emit changed();
}
QStringList SystemTools::bookmarks() const { return settings_.value("bookmarks").toStringList(); }
void SystemTools::log(const QString &s) {
    logs_.prepend(QDateTime::currentDateTime().toString(Qt::ISODate) + " " + s.left(2048));
    while (logs_.size() > 200) logs_.removeLast();
    const auto name = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/terminal.log";
    QFile output(name);
    if (output.size() > 1024*1024) { QFile::remove(name + ".1"); output.rename(name + ".1"); output.setFileName(name); }
    if (output.open(QIODevice::WriteOnly | QIODevice::Append)) output.write((logs_.first() + '\n').toUtf8());
    emit notification(s);
    emit changed();
}
qint64 SystemTools::diskAvailableBytes() const {
    QStorageInfo info(QStringLiteral("/var/lib/orange-pi-terminal"));
    if (!info.isValid() || !info.isReady()) return -1;
    return info.bytesAvailable();
}

// 本机热点（pi-module-ap）的 SSID。wlan0 正在广播它自己的名字，WiFi 列表里
// 出现这个名字等于给用户挖坑：点下去 Pi 就从 AP 切成 station，模块（192.168.50.x）
// 立刻掉线，热点网段还会跟 eth0 上的边链路抢路由。
// 只读查询，异步一次后缓存；connectWifi 另有同步兜底（见那里）。
void SystemTools::loadApSsid(std::function<void()> done) {
    if (apSsidLoaded_ || apSsidQueryRunning_) {
        if (done) done();
        return;
    }
    apSsidQueryRunning_ = true;
    auto *process = new QProcess(this);
    auto called = std::make_shared<bool>(false);
    auto finish = [this, process, called, done](bool ok) {
        if (!*called) *called = true; else return;
        const QString text = ok ? QString::fromUtf8(process->readAllStandardOutput()).trimmed()
                                : QString();
        process->deleteLater();
        apSsidQueryRunning_ = false;
        apSsidLoaded_ = true;
        // nmcli -t 输出 `802-11-wireless.ssid:PI_MODULE_NET`；也兼容只有 SSID 的情况。
        const int sep = text.indexOf(QLatin1Char(':'));
        apSsid_ = sep >= 0 ? text.mid(sep + 1).trimmed() : text;
        if (done) done();
    };
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [finish](int, QProcess::ExitStatus) { finish(true); });
    connect(process, &QProcess::errorOccurred, this,
            [finish](QProcess::ProcessError) { finish(false); });
    QTimer::singleShot(2000, process, [process] {
        if (process->state() != QProcess::NotRunning) process->kill();
    });
    process->start(QStringLiteral("nmcli"), {QStringLiteral("-t"), QStringLiteral("-f"),
                                             QStringLiteral("802-11-wireless.ssid"),
                                             QStringLiteral("connection"), QStringLiteral("show"),
                                             QStringLiteral("pi-module-ap")});
}

void SystemTools::scanWifi() {
    if (wifiScanning_) return;
    wifiScanning_ = true;
    emit wifiScanningChanged();
    // 顺手刷新本机热点 SSID：扫描结果回来时用它把自身热点剔掉。
    loadApSsid();
    auto *process = new QProcess(this);
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process](int, QProcess::ExitStatus) {
        QStringList out;
        QVariantList networks;
        QSet<QString> seen;
        // nmcli -t 的转义：值内的 ':' 写成 "\:"、'\' 写成 "\\"，字段之间才是裸 ':'。
        // 必须逐字符扫描，不能直接 split(':')，否则带冒号的 SSID 会拆错。
        const auto splitTerse=[](const QString &line) {
            QStringList parts; QString current;
            for (int i = 0; i < line.size(); ++i) {
                const QChar ch = line.at(i);
                if (ch == QLatin1Char('\\') && i + 1 < line.size()) {
                    current.append(line.at(++i));
                    continue;
                }
                if (ch == QLatin1Char(':')) { parts.append(current); current.clear(); continue; }
                current.append(ch);
            }
            parts.append(current);
            return parts;
        };
        for (const QByteArray &raw : process->readAllStandardOutput().split('\n')) {
            const QString line = QString::fromUtf8(raw).trimmed();
            if (line.isEmpty()) continue;
            const QStringList fields = splitTerse(line);
            if (fields.isEmpty()) continue;
            const QString ssid = fields.value(0).trimmed();
            if (ssid.isEmpty() || seen.contains(ssid)) continue;   // 隐藏 SSID 记为空，跳过
            // 本机正在广播的热点不列出来：Pi 连自己的 AP 会把 wlan0 从 AP 切成
            // station，模块直接掉线，热点网段还会跟 eth0 的边链路抢默认路由。
            if (!this->apSsid_.isEmpty() && ssid == this->apSsid_) continue;
            seen.insert(ssid);
            out.append(ssid);
            networks.append(QVariantMap{
                {QStringLiteral("ssid"), ssid},
                {QStringLiteral("signal"), fields.value(1).toInt()},
                {QStringLiteral("security"), fields.value(2).trimmed()},
                {QStringLiteral("connected"), fields.value(3).trimmed() == QLatin1String("*")},
            });
        }
        process->deleteLater();
        wifiScanning_ = false;
        wifiNetworks_ = networks;
        emit wifiScanningChanged();
        emit wifiNetworksChanged();
        emit wifiScanFinished(out);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError) {
        process->deleteLater();
        wifiScanning_ = false;
        emit wifiScanningChanged();
        emit wifiScanFinished({});
    });
    // 12 s 兜底：nmcli 卡住时不能让弹窗一直转。
    QTimer::singleShot(12000, process, [process] {
        if (process->state() != QProcess::NotRunning) process->kill();
    });
    process->start(QStringLiteral("nmcli"), {QStringLiteral("-t"), QStringLiteral("-f"),
                                            QStringLiteral("SSID,SIGNAL,SECURITY,IN-USE"),
                                            QStringLiteral("device"),
                                            QStringLiteral("wifi"), QStringLiteral("list")});
}

void SystemTools::connectWifi(const QString &ssid, const QString &password) {
    if (wifiConnecting_ || ssid.trimmed().isEmpty()) return;
    // 硬性拦截：绝不能连本机自己广播的热点。
    // 列表层已经过滤（scanWifi），这里再挡一次——SSID 也可能由设置页/脚本直接传进来。
    // 真连上去的后果：wlan0 从 AP 变 station，模块 192.168.50.x 掉线，
    // 同一网段还会跟 eth0 上的边链路抢路由，边就断了。
    QString selfSsid = apSsid_;
    if (selfSsid.isEmpty()) {
        // 缓存还没填（刚开机就点连接）：同步查一次，上限 800ms。
        // 这是低频动作，宁可卡这 0.8s 也不能把设备连断。
        QProcess probe;
        probe.start(QStringLiteral("nmcli"),
                    {QStringLiteral("-t"), QStringLiteral("-f"),
                     QStringLiteral("802-11-wireless.ssid"),
                     QStringLiteral("connection"), QStringLiteral("show"),
                     QStringLiteral("pi-module-ap")});
        if (probe.waitForFinished(800) && probe.exitStatus() == QProcess::NormalExit) {
            const QString text = QString::fromUtf8(probe.readAllStandardOutput()).trimmed();
            const int sep = text.indexOf(QLatin1Char(':'));
            selfSsid = sep >= 0 ? text.mid(sep + 1).trimmed() : text;
        }
        apSsid_ = selfSsid;
        apSsidLoaded_ = true;
    }
    if (!selfSsid.isEmpty() && ssid.trimmed() == selfSsid) {
        log(i18n::t(QStringLiteral("不能连接本机热点 %1：连上后模块与边链路都会断")).arg(selfSsid));
        emit wifiConnectFinished(false, i18n::t(QStringLiteral("这是本机自己广播的热点")));
        return;
    }
    wifiConnecting_ = true;
    emit wifiConnectingChanged();
    auto *process = new QProcess(this);
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process, ssid](int code, QProcess::ExitStatus status) {
        const QString error = QString::fromUtf8(process->readAllStandardError()).trimmed();
        process->deleteLater();
        wifiConnecting_ = false;
        emit wifiConnectingChanged();
        emit wifiConnectFinished(status == QProcess::NormalExit && code == 0,
                                 error.isEmpty() ? ssid : error);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, ssid](QProcess::ProcessError) {
        process->deleteLater();
        wifiConnecting_ = false;
        emit wifiConnectingChanged();
        emit wifiConnectFinished(false, ssid);
    });
    // 30 s 兜底：认证阶段可能慢，但不能让弹窗一直转。
    QTimer::singleShot(30000, process, [process] {
        if (process->state() != QProcess::NotRunning) process->kill();
    });
    process->start(QStringLiteral("nmcli"), {QStringLiteral("device"), QStringLiteral("wifi"),
                                            QStringLiteral("connect"), ssid.trimmed(),
                                            QStringLiteral("password"), password});
}

void SystemTools::disconnectWifi() {
    if (wifiConnecting_) return;
    wifiConnecting_ = true;
    emit wifiConnectingChanged();
    // nmcli device disconnect 需要接口名，先从 device 列表里找出无线那张网卡。
    // 这一步也走异步：旧实现 waitForFinished(2000)，点一下「断开」界面直接冻 2 s，
    // 而且失败时 wifiConnecting_ 会卡在 true（没有 errorOccurred 兜底）。
    auto *discover = new QProcess(this);
    connect(discover, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, discover](int, QProcess::ExitStatus) {
        const QString output = QString::fromUtf8(discover->readAllStandardOutput());
        discover->deleteLater();
        QString iface;
        for (const QString &line : output.split('\n')) {
            const QStringList parts = line.trimmed().split(QLatin1Char(':'));
            if (parts.size() >= 2 && parts.at(1) == QLatin1String("wifi")) {
                iface = parts.at(0);
                break;
            }
        }
        completeDisconnectWifi(iface);
    });
    connect(discover, &QProcess::errorOccurred, this, [this, discover](QProcess::ProcessError) {
        discover->deleteLater();
        completeDisconnectWifi(QString());
    });
    // 与连接路径同一个上限 2 s：探测只读列表，正常是毫秒级。
    QTimer::singleShot(2000, discover, [discover] {
        if (discover->state() != QProcess::NotRunning) discover->kill();
    });
    discover->start(QStringLiteral("nmcli"), {QStringLiteral("-t"), QStringLiteral("-f"),
                                              QStringLiteral("DEVICE,TYPE"), QStringLiteral("device")});
}

void SystemTools::completeDisconnectWifi(const QString &iface) {
    if (iface.isEmpty()) {
        wifiConnecting_ = false;
        emit wifiConnectingChanged();
        emit wifiConnectFinished(false, i18n::t(QStringLiteral("没有找到无线网卡")));
        return;
    }
    auto *process = new QProcess(this);
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process](int code, QProcess::ExitStatus status) {
        const QString error = QString::fromUtf8(process->readAllStandardError()).trimmed();
        process->deleteLater();
        wifiConnecting_ = false;
        emit wifiConnectingChanged();
        refreshStatus();
        emit wifiConnectFinished(status == QProcess::NormalExit && code == 0, error);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError) {
        process->deleteLater();
        wifiConnecting_ = false;
        emit wifiConnectingChanged();
        emit wifiConnectFinished(false, i18n::t(QStringLiteral("断开失败")));
    });
    // 10 s 兜底，避免按钮一直转。
    QTimer::singleShot(10000, process, [process] {
        if (process->state() != QProcess::NotRunning) process->kill();
    });
    process->start(QStringLiteral("nmcli"), {QStringLiteral("device"), QStringLiteral("disconnect"), iface});
}

int SystemTools::adviceTimeoutMs() const
{
    QSettings settings;
    return settings.value(QStringLiteral("advice/timeoutMs"), 30000).toInt();
}

void SystemTools::setAdviceTimeoutMs(int value)
{
    // 上限 120 s：实测单条文案（含后端脚本开销）在 Pi 4 上约 20-70 s，
    // 60 s 封顶会让「选到最大也超时」。120 s 作为保险丝，不是常态。
    const int bounded = qBound(5000, value, 120000);
    QSettings settings;
    settings.setValue(QStringLiteral("advice/timeoutMs"), bounded);
    emit adviceTimeoutMsChanged();
}

bool SystemTools::adviceTextEnabled() const
{
    QSettings settings;
    return settings.value(QStringLiteral("advice/textEnabled"), true).toBool();
}

void SystemTools::setAdviceTextEnabled(bool enabled)
{
    QSettings settings;
    settings.setValue(QStringLiteral("advice/textEnabled"), enabled);
    emit adviceTextEnabledChanged();
}

void SystemTools::pauseBackground()
{
    if (backgroundPaused_) return;
    backgroundPaused_ = true;
    emit backgroundPausedChanged();
}

void SystemTools::resumeBackground()
{
    if (!backgroundPaused_) return;
    backgroundPaused_ = false;
    emit backgroundPausedChanged();
}

void SystemTools::hotspot(bool enabled) {
    if (!enabled && (!hotspotLeases_.isEmpty() || !pendingHotspotLeases_.isEmpty())) {
        log(i18n::t(QStringLiteral("当前模块会话仍需要热点，暂不关闭")));
        return;
    }
    if (enabled) hotspotUserPinned_ = true;
    else hotspotUserPinned_ = false;
    setHotspot(enabled, [this, enabled](bool ready, bool active) {
        if (ready && active == enabled && enabled) hotspotUserPinned_ = true;
        if (ready && !active && !enabled) {
            hotspotOpenedByTerminal_ = false;
            setHotspotOwnershipMarker(false);
        }
    });
}
void SystemTools::acquireHotspotLease(const QString &owner) {
    if (owner.isEmpty() || hotspotLeases_.contains(owner) || pendingHotspotLeases_.contains(owner)) return;
    pendingHotspotLeases_.insert(owner);
    processHotspotLeaseRequests();
}
void SystemTools::releaseHotspotLease(const QString &owner) {
    pendingHotspotLeases_.remove(owner);
    hotspotLeases_.remove(owner);
    if (!hotspotLeases_.isEmpty() || !pendingHotspotLeases_.isEmpty() ||
        !hotspotOpenedByTerminal_ || hotspotUserPinned_) return;
    setHotspot(false, [this](bool ready, bool active) {
        if (ready && !active) {
            hotspotOpenedByTerminal_ = false;
            setHotspotOwnershipMarker(false);
        }
    });
}
void SystemTools::processHotspotLeaseRequests() {
    if (pendingHotspotLeases_.isEmpty() || hotspotBusy_) return;
    queryHotspot([this](bool known, bool active) {
        if (pendingHotspotLeases_.isEmpty()) return;
        if (!known) { completeHotspotLeaseRequests(false); return; }
        if (active) { completeHotspotLeaseRequests(true); return; }
        // Persist ownership intent before running nmcli so an unclean exit
        // during activation can recover and release this app-owned AP later.
        hotspotOpenedByTerminal_ = true;
        setHotspotOwnershipMarker(true);
        setHotspot(true, [this](bool ready, bool enabled) {
            if (!(ready && enabled) && !hotspotUserPinned_) {
                hotspotOpenedByTerminal_ = false;
                setHotspotOwnershipMarker(false);
            }
            completeHotspotLeaseRequests(ready && enabled);
            if (pendingHotspotLeases_.isEmpty() && hotspotLeases_.isEmpty() &&
                hotspotOpenedByTerminal_ && !hotspotUserPinned_) {
                setHotspot(false, [this](bool offKnown, bool off) {
                    if (offKnown && !off) {
                        hotspotOpenedByTerminal_ = false;
                        setHotspotOwnershipMarker(false);
                    }
                });
            }
        });
    });
}
void SystemTools::completeHotspotLeaseRequests(bool ready) {
    const auto owners = pendingHotspotLeases_.values();
    pendingHotspotLeases_.clear();
    if (ready) for (const auto &owner : owners) hotspotLeases_.insert(owner);
    for (const auto &owner : owners) emit hotspotLeaseReady(owner, ready);
}
QString SystemTools::hotspotOwnershipMarker() const {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/hotspot-owned-by-terminal";
}
void SystemTools::setHotspotOwnershipMarker(bool owned) {
    const QString path = hotspotOwnershipMarker();
    if (owned) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile marker(path);
        if (marker.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            marker.write("pi-module-ap\n");
            marker.close();
        }
    } else QFile::remove(path);
}
void SystemTools::setHotspot(bool enabled, std::function<void(bool, bool)> done) {
    if (hotspotBusy_) {
        if (done) QTimer::singleShot(100, this, [this, enabled, done] { setHotspot(enabled, done); });
        return;
    }
    hotspotBusy_ = true; emit changed();
    auto activate=[this,enabled,done](bool known, bool active) {
        if (known && active == enabled) {
            hotspotBusy_ = false; emit changed();
            log(enabled ? i18n::t(QStringLiteral("热点已开启")) : i18n::t(QStringLiteral("热点已关闭")));
            if (done) done(true, active);
            QTimer::singleShot(0, this, &SystemTools::processHotspotLeaseRequests);
            return;
        }
        auto *p = new QProcess(this);
        auto timedOut = std::make_shared<bool>(false);
        QTimer::singleShot(35000,p,[p,timedOut] { if(p->state()!=QProcess::NotRunning){*timedOut=true;p->kill();} });
        connect(p,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this,p,enabled,timedOut,done](int code,auto) {
            const auto error=QString::fromUtf8(p->readAllStandardError()).trimmed();
            p->deleteLater();
            queryHotspot([this,enabled,code,error,timedOut,done](bool known,bool active) {
                hotspotBusy_=false;emit changed();
                if (*timedOut) log(i18n::t(QStringLiteral("热点操作超时，请检查NetworkManager")));
                else if (known && active==enabled) log(enabled?i18n::t(QStringLiteral("热点已开启")):i18n::t(QStringLiteral("热点已关闭")));
                else log(i18n::t(QStringLiteral("热点操作未完成：%1")).arg(error.isEmpty()
                    ? i18n::t(code ? QStringLiteral("NetworkManager返回失败") : QStringLiteral("无法确认实际状态"))
                    : error.left(240)));
                refreshStatus();
                if (done) done(known && active == enabled, active);
                QTimer::singleShot(0, this, &SystemTools::processHotspotLeaseRequests);
            });
        });
        connect(p,&QProcess::errorOccurred,this,[this,p,done,enabled](auto error) {
            if(error!=QProcess::FailedToStart)return;
            hotspotBusy_=false;emit changed();log(i18n::t(QStringLiteral("热点进程无法启动：%1")).arg(p->errorString()));p->deleteLater();
            if (done) done(false, hotspotActive_);
            QTimer::singleShot(0, this, &SystemTools::processHotspotLeaseRequests);
        });
        QStringList args{"--wait","30","connection",enabled ? "up" : "down","pi-module-ap"};
        // Optional target deployment grants these two exact commands only.
        // Desktop installs keep using their normal NetworkManager policy.
        if (qEnvironmentVariableIntValue("ORANGE_PI_HOTSPOT_SUDO") == 1) {
            args.prepend("/usr/bin/nmcli"); args.prepend("-n");
            p->start("sudo", args);
        } else p->start("nmcli", args);
    };
    // A down request against an already inactive profile is a successful no-op.
    // Both paths confirm actual NM state; never infer AP state from Wi-Fi IP.
    queryHotspot(activate);
}
void SystemTools::requestPowerAction(const QString &action) {
    if (powerActionBusy_) return;
    const QString command = action == "poweroff" ? "poweroff" : action == "reboot" ? "reboot" : QString{};
    if (command.isEmpty()) { log(i18n::t(QStringLiteral("拒绝未知电源操作"))); return; }
    powerActionBusy_ = true; emit changed();
    auto *process = new QProcess(this);
    auto *timeout = new QTimer(process); timeout->setSingleShot(true); timeout->setInterval(8000);
    connect(timeout, &QTimer::timeout, process, [process] {
        if (process->state() != QProcess::NotRunning) process->kill();
    });
    connect(process, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this,
        [this,process,timeout,command](int exitCode,QProcess::ExitStatus) {
            timeout->stop();
            const QString error=QString::fromUtf8(process->readAllStandardError()).trimmed().left(240);
            powerActionBusy_=false; emit changed();
            if (exitCode==0) log(command=="poweroff"?i18n::t(QStringLiteral("已向系统提交关机请求")):i18n::t(QStringLiteral("已向系统提交重启请求")));
            else log(i18n::t(QStringLiteral("电源操作失败（sudo/systemctl权限不足或系统拒绝）：%1"))
                         .arg(error.isEmpty() ? i18n::t(QStringLiteral("退出码 %1")).arg(exitCode) : error));
            process->deleteLater();
        });
    connect(process, &QProcess::errorOccurred, this, [this,process,timeout](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        timeout->stop(); powerActionBusy_=false; emit changed();
        log(i18n::t(QStringLiteral("无法启动sudo，未执行电源操作"))); process->deleteLater();
    });
    // Fixed executable and strict action allowlist; -n avoids hidden prompts.
    process->start("sudo", {"-n", "/usr/bin/systemctl", command});
    timeout->start();
}
void SystemTools::queryHotspot(std::function<void(bool,bool)> done) {
    if (hotspotQueryBusy_) {
        if(done) QTimer::singleShot(100,this,[this,done] { queryHotspot(done); });
        return;
    }
    hotspotQueryBusy_=true;
    auto *p=new QProcess(this);
    auto finish=[this,p,done](bool ok) {
        if (!p || p->property("queryFinished").toBool()) return;
        p->setProperty("queryFinished", true);
        const auto names=QString::fromUtf8(p->readAllStandardOutput()).split('\n');
        const bool nextActive=ok && names.contains("pi-module-ap");
        const bool hotspotDiff=(hotspotKnown_!=ok)||(hotspotActive_!=nextActive);
        hotspotKnown_=ok;hotspotActive_=nextActive;
        hotspotQueryBusy_=false;
        deviceStatus_["hotspotActive"]=hotspotActive_;deviceStatus_["hotspotKnown"]=hotspotKnown_;
        if(hotspotDiff) { emit networkChanged(); emit changed(); }
        p->deleteLater();if(done)done(hotspotKnown_,hotspotActive_);
    };
    connect(p,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[finish](int code,auto) {finish(code==0);});
    connect(p,&QProcess::errorOccurred,this,[finish](auto error) {if(error==QProcess::FailedToStart)finish(false);});
    QTimer::singleShot(5000,p,[p] {if(p->state()!=QProcess::NotRunning)p->kill();});
    p->start("nmcli",{"-t","-f","NAME","connection","show","--active"});
}
