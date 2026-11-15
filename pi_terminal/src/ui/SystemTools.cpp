#include "SystemTools.h"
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
        qWarning("内置电视频道表缺失: %s", qPrintable(file.fileName()));
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

QVariantMap SystemTools::localMusicMetadata(const QString &relative) const {
    if (localMusicMetadataCache_.contains(relative)) return localMusicMetadataCache_.value(relative);
    const auto path = safePath(relative);
    if (path.isEmpty() || !QFileInfo(path).isFile()) return {};
    const auto ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    if (ffprobe.isEmpty()) return QVariantMap{{QStringLiteral("title"), QFileInfo(path).completeBaseName()}};
    QProcess probe;
    probe.start(ffprobe, {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-print_format"), QStringLiteral("json"),
        QStringLiteral("-show_entries"), QStringLiteral("format_tags:format=duration:stream=codec_type,disposition:stream_tags"), path});
    if (!probe.waitForFinished(2500)) { probe.kill(); return {}; }
    const auto object = QJsonDocument::fromJson(probe.readAllStandardOutput()).object();
    const auto format = object.value(QStringLiteral("format")).toObject();
    const auto tags = format.value(QStringLiteral("tags")).toObject();
    auto tag = [&tags](const QStringList &keys) {
        for (const auto &key : keys) if (!tags.value(key).toString().isEmpty()) return tags.value(key).toString();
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
    if (result.value(QStringLiteral("title")).toString().isEmpty()) result.insert(QStringLiteral("title"), QFileInfo(path).completeBaseName());
    const auto coverDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/music-covers");
    const auto key = QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha1).toHex();
    const auto cover = QDir(coverDir).filePath(QString::fromLatin1(key) + QStringLiteral(".jpg"));
    if (!QFileInfo::exists(cover)) {
        const auto ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
        if (!ffmpeg.isEmpty()) {
            QDir().mkpath(coverDir);
            QProcess extract;
            extract.start(ffmpeg, {QStringLiteral("-y"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-i"), path,
                QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-frames:v"), QStringLiteral("1"), cover});
            extract.waitForFinished(4000);
            if (extract.exitStatus() != QProcess::NormalExit || extract.exitCode() != 0) QFile::remove(cover);
        }
    }
    if (QFileInfo(cover).isFile()) result.insert(QStringLiteral("coverUrl"), QUrl::fromLocalFile(cover).toString());
    localMusicMetadataCache_.insert(relative, result);
    return result;
}
QString musicCliExecutable() {
    const auto fromPath=QStandardPaths::findExecutable(QStringLiteral("ncm-cli"));
    if(!fromPath.isEmpty())return fromPath;
    const QStringList candidates={
        QDir::home().filePath(QStringLiteral(".local/opt/ncm-cli/bin/ncm-cli")),
        QDir::home().filePath(QStringLiteral(".npm-global/bin/ncm-cli")),
        QDir::home().filePath(QStringLiteral(".local/bin/ncm-cli"))
    };
    for(const auto &candidate:candidates)if(QFileInfo(candidate).isExecutable())return candidate;
    return {};
}
QString musicCliPathEnvironment() {
    const auto nodeBin=QDir::home().filePath(QStringLiteral(".local/opt/node-v24.22.0/bin"));
    const auto cliBin=QDir::home().filePath(QStringLiteral(".local/opt/ncm-cli/bin"));
    const auto mpvBin=QDir::home().filePath(QStringLiteral(".local/opt/mpv/usr/bin"));
    return nodeBin+QLatin1Char(':')+cliBin+QLatin1Char(':')+mpvBin+QLatin1Char(':')+qEnvironmentVariable("PATH");
}
QString localMpvLibraryDirectory() {
    auto arch=QSysInfo::currentCpuArchitecture();
    if(arch==QStringLiteral("arm64") || arch.startsWith(QStringLiteral("armv8")))arch=QStringLiteral("aarch64");
    return QDir::home().filePath(QStringLiteral(".local/opt/mpv/usr/lib/%1-linux-gnu").arg(arch));
}
bool SystemTools::musicCliAvailable() const {
    return !musicCliExecutable().isEmpty();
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
bool SystemTools::prepareMusicCliProcess() {
    if(musicCliProcess_.state()==QProcess::NotRunning)return true;
    // Library requests may not interrupt another request or playback transport.
    return false;
}
bool SystemTools::musicCliHasNextPlaylistPage() const {
    if(musicCliPlaylistId_.isEmpty() || musicCliTracks_.size()<50 || musicCliPlaylistOffset_+musicCliTracks_.size()>=500)return false;
    return musicCliPlaylistTotal_<=0 || musicCliPlaylistOffset_+musicCliTracks_.size()<musicCliPlaylistTotal_;
}
bool SystemTools::launchMusicCliSetup(const QString &action) {
    if(action!=QStringLiteral("configure") && action!=QStringLiteral("login"))return false;
    if(!musicCliAvailable()) {
        musicCliError_=QStringLiteral("ncm-cli is not installed. Install Node.js 18+ and @music163/ncm-cli first.");
        emit musicCliChanged();
        return false;
    }
    const auto terminal=QStandardPaths::findExecutable(QStringLiteral("x-terminal-emulator"));
    if(terminal.isEmpty()) {
        musicCliError_=QStringLiteral("No terminal emulator was found to run the official interactive CLI.");
        emit musicCliChanged();
        return false;
    }
    const auto title=action==QStringLiteral("configure")?QStringLiteral("NetEase CLI setup"):QStringLiteral("NetEase QR login");
    const auto mpvLibArch=QFileInfo(localMpvLibraryDirectory()).fileName();
    const auto script=QStringLiteral("export PATH=\"$HOME/.local/opt/node-v24.22.0/bin:$HOME/.local/opt/ncm-cli/bin:$HOME/.local/opt/mpv/usr/bin:$PATH\"; export LD_LIBRARY_PATH=\"$HOME/.local/opt/mpv/usr/lib/%3:${LD_LIBRARY_PATH:-}\"; ncm-cli %1; rc=$?; echo; echo '%2'; read -r -p 'Press Enter to close...' _; exit $rc")
        .arg(action,title,mpvLibArch);
    qint64 pid=0;
    const bool started=QProcess::startDetached(terminal,{QStringLiteral("-T"),title,QStringLiteral("-e"),QStringLiteral("/bin/bash"),QStringLiteral("-lc"),script},QDir::homePath(),&pid);
    if(!started)musicCliError_=QStringLiteral("Could not open a terminal for the official CLI.");
    else musicCliError_.clear();
    emit musicCliChanged();
    return started;
}
bool SystemTools::musicCliSearch(const QString &keyword,const QString &type) {
    const auto executable=musicCliExecutable();
    if(executable.isEmpty()) {
        musicCliError_=QStringLiteral("ncm-cli is not installed."); emit musicCliChanged(); return false;
    }
    if(keyword.trimmed().isEmpty())return false;
    if(type!=QStringLiteral("song") && type!=QStringLiteral("playlist"))return false;
    if(!prepareMusicCliProcess())return false;
    musicCliAction_=QStringLiteral("search"); musicCliSearchType_=type; musicCliOutput_.clear(); musicCliError_.clear(); musicCliTracks_.clear();
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PATH"),musicCliPathEnvironment());
    const auto mpvLib=localMpvLibraryDirectory();
    env.insert(QStringLiteral("LD_LIBRARY_PATH"),mpvLib+QLatin1Char(':')+env.value(QStringLiteral("LD_LIBRARY_PATH")));
    musicCliProcess_.setProcessEnvironment(env);
    musicCliProcess_.setProgram(executable);
    musicCliProcess_.setArguments({QStringLiteral("search"),type,QStringLiteral("--keyword"),keyword.trimmed(),QStringLiteral("--limit"),QStringLiteral("20"),QStringLiteral("--output"),QStringLiteral("json")});
    musicCliProcess_.start();
    emit musicCliChanged();
    return true;
}
bool SystemTools::musicCliControl(const QString &action) {
    if(action==QStringLiteral("state") || action==QStringLiteral("pause") || action==QStringLiteral("resume") || action==QStringLiteral("stop"))
        return musicPlayback_.control(action);
    const auto executable=musicCliExecutable();
    if(executable.isEmpty()) {
        musicCliError_=QStringLiteral("ncm-cli is not installed."); emit musicCliChanged(); return false;
    }
    QStringList args;
    if(action==QStringLiteral("pause") || action==QStringLiteral("resume") || action==QStringLiteral("stop") ||
       action==QStringLiteral("next") || action==QStringLiteral("prev") || action==QStringLiteral("state") ||
       action==QStringLiteral("queue"))args.append(action);
    else if(action==QStringLiteral("logout"))args={QStringLiteral("logout"),QStringLiteral("--output"),QStringLiteral("json")};
    else if(action==QStringLiteral("recommend"))args={QStringLiteral("recommend"),QStringLiteral("daily"),QStringLiteral("--limit"),QStringLiteral("20")};
    else return false;
    if(!prepareMusicCliProcess())return false;
    musicCliAction_=action; musicCliOutput_.clear(); musicCliError_.clear();
    auto env=QProcessEnvironment::systemEnvironment(); env.insert(QStringLiteral("PATH"),musicCliPathEnvironment());
    const auto mpvLib=localMpvLibraryDirectory();
    env.insert(QStringLiteral("LD_LIBRARY_PATH"),mpvLib+QLatin1Char(':')+env.value(QStringLiteral("LD_LIBRARY_PATH")));
    musicCliProcess_.setProcessEnvironment(env); musicCliProcess_.setProgram(executable); musicCliProcess_.setArguments(args); musicCliProcess_.start();
    emit musicCliChanged(); return true;
}
bool SystemTools::musicCliPlaylists(const QString &scope) {
    if(scope!=QStringLiteral("created") && scope!=QStringLiteral("collected"))return false;
    const auto executable=musicCliExecutable();
    if(executable.isEmpty()) { musicCliError_=QStringLiteral("ncm-cli is not installed."); emit musicCliChanged(); return false; }
    if(!prepareMusicCliProcess())return false;
    musicCliAction_=QStringLiteral("playlistList"); musicCliSearchType_=QStringLiteral("playlist"); musicCliPlaylistId_.clear(); musicCliPlaylistOffset_=0; musicCliPlaylistTotal_=0; musicCliOutput_.clear(); musicCliError_.clear(); musicCliTracks_.clear();
    auto env=QProcessEnvironment::systemEnvironment(); env.insert(QStringLiteral("PATH"),musicCliPathEnvironment());
    musicCliProcess_.setProcessEnvironment(env); musicCliProcess_.setProgram(executable);
    musicCliProcess_.setArguments({QStringLiteral("playlist"),scope,QStringLiteral("--limit"),QStringLiteral("100"),QStringLiteral("--output"),QStringLiteral("json")});
    musicCliProcess_.start(); emit musicCliChanged(); return true;
}
bool SystemTools::musicCliPlaylistTracks(const QString &playlistId,int offset,int total) {
    static const QRegularExpression playlistIdPattern(QStringLiteral("^[A-Za-z0-9_-]{8,128}$"));
    if(!playlistIdPattern.match(playlistId).hasMatch() || offset<0 || offset>=500)return false;
    const auto executable=musicCliExecutable();
    if(executable.isEmpty()) { musicCliError_=QStringLiteral("ncm-cli is not installed."); emit musicCliChanged(); return false; }
    if(!prepareMusicCliProcess())return false;
    musicCliAction_=QStringLiteral("playlistTracks"); musicCliSearchType_=QStringLiteral("song"); musicCliPlaylistId_=playlistId;
    musicCliPlaylistOffset_=offset; musicCliPlaylistTotal_=qMax(0,total); musicCliOutput_.clear(); musicCliError_.clear(); musicCliTracks_.clear();
    auto env=QProcessEnvironment::systemEnvironment(); env.insert(QStringLiteral("PATH"),musicCliPathEnvironment());
    musicCliProcess_.setProcessEnvironment(env); musicCliProcess_.setProgram(executable);
    musicCliProcess_.setArguments({QStringLiteral("playlist"),QStringLiteral("tracks"),QStringLiteral("--playlistId"),playlistId,QStringLiteral("--limit"),QStringLiteral("50"),QStringLiteral("--offset"),QString::number(offset),QStringLiteral("--output"),QStringLiteral("json")});
    musicCliProcess_.start(); emit musicCliChanged(); return true;
}
bool SystemTools::musicCliPlay(const QString &encryptedId,const QString &originalId,const QString &type) {
    static const QRegularExpression encryptedPattern(QStringLiteral("^[A-Za-z0-9_-]{16,128}$"));
    static const QRegularExpression originalPattern(QStringLiteral("^[0-9]{1,20}$"));
    if(!encryptedPattern.match(encryptedId).hasMatch() || !originalPattern.match(originalId).hasMatch() ||
       (type!=QStringLiteral("song") && type!=QStringLiteral("playlist")))return false;
    const auto executable=musicCliExecutable();
    if(executable.isEmpty()) { musicCliError_=QStringLiteral("ncm-cli is not installed."); emit musicCliChanged(); return false; }
    auto env=QProcessEnvironment::systemEnvironment(); env.insert(QStringLiteral("PATH"),musicCliPathEnvironment());
    const auto mpvLib=localMpvLibraryDirectory();
    env.insert(QStringLiteral("LD_LIBRARY_PATH"),mpvLib+QLatin1Char(':')+env.value(QStringLiteral("LD_LIBRARY_PATH")));
    musicPlayback_.configure(executable,env);
    return musicPlayback_.play({QStringLiteral("play"),type==QStringLiteral("playlist")?QStringLiteral("--playlist"):QStringLiteral("--song"),QStringLiteral("--encrypted-id"),encryptedId,QStringLiteral("--original-id"),originalId});
}
bool SystemTools::musicCliVolume(int volume) {
    return musicPlayback_.control(QStringLiteral("volume"),QString::number(qBound(0,volume,100)));
}
bool SystemTools::musicCliCheckLogin() {
    const auto executable=musicCliExecutable();
    if(executable.isEmpty()) { musicCliAuthenticated_=false; musicCliError_=QStringLiteral("ncm-cli is not installed."); emit musicCliChanged(); return false; }
    if(musicCliProcess_.state()!=QProcess::NotRunning)return false;
    musicCliAction_=QStringLiteral("loginCheck"); musicCliOutput_.clear(); musicCliError_.clear();
    auto env=QProcessEnvironment::systemEnvironment(); env.insert(QStringLiteral("PATH"),musicCliPathEnvironment());
    musicCliProcess_.setProcessEnvironment(env); musicCliProcess_.setProgram(executable);
    musicCliProcess_.setArguments({QStringLiteral("login"),QStringLiteral("--check")});
    musicCliProcess_.start(); emit musicCliChanged(); return true;
}
bool SystemTools::musicCliSeek(int positionSeconds) {
    if(positionSeconds<0)return false;
    return musicPlayback_.control(QStringLiteral("seek"),QString::number(positionSeconds));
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
    static const QStringList prefixes{QStringLiteral("time/"), QStringLiteral("weather/"),
                                      QStringLiteral("layout/"), QStringLiteral("about/"),
                                      QStringLiteral("calc/")};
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
    return settings_.value(key, fallback).toString();
}
bool SystemTools::settingsWrite(const QString &key, const QString &value) {
    if (!pageSettingKeyAllowed(key)) { qWarning("page settings: rejected key %s", qPrintable(key.left(96))); return false; }
    if (value.toUtf8().size() > kPageSettingMaxBytes) { qWarning("page settings: value too large for %s", qPrintable(key)); return false; }
    settings_.setValue(key, value);
    settings_.sync();
    return true;
}
void SystemTools::setUiLanguage(const QString &language) {
    const auto normalized = language == QStringLiteral("en") ? QStringLiteral("en") : QStringLiteral("zh");
    if (uiLanguage() == normalized) return;
    settings_.setValue("uiLanguage", normalized); settings_.sync();
    emit changed();
}
SystemTools::SystemTools(QObject *p) : QObject(p), speech_(this) {
    qApp->installEventFilter(this);
    // 不在构造函数里同步解析词典（46 万行，Pi 3B 上 2–6 s），先让首帧出来。
    // 延后到启动完成之后：singleShot(0) 会落在事件循环第一轮，与启动动画、
    // 首屏交互、UI 自动化用例的操作窗口重叠，反而把它们卡住。
    QTimer::singleShot(3000, this, [this] {
        if (!dictionariesLoaded_) loadPinyinDictionaries();
    });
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
                    log(QStringLiteral("所选播报输出设备已断开，改回跟随系统"));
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
        if (code != 0) log("语音播报失败，请检查音频输出：" + QString::fromUtf8(speechProcess_.readAllStandardError()).left(160));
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
        if (error == QProcess::FailedToStart) { speechTimeout_.stop(); pendingSpeech_.clear(); setSpeechActive(false); log("无法启动中文语音引擎"); }
    });
    connect(&musicCliProcess_, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus status) {
        if(musicCliAction_==QStringLiteral("loginCheck")) {
            musicCliProcess_.readAllStandardOutput(); musicCliProcess_.readAllStandardError();
            musicCliOutput_.clear(); musicCliError_.clear();
            musicCliAuthenticated_=status==QProcess::NormalExit && code==0;
            emit musicCliChanged();
            return;
        }
        musicCliOutput_=QString::fromUtf8(musicCliProcess_.readAllStandardOutput()).trimmed();
        musicCliError_=QString::fromUtf8(musicCliProcess_.readAllStandardError()).trimmed();
        static const QRegularExpression ansi(QStringLiteral("\\x1B\\[[0-?]*[ -/]*[@-~]"));
        musicCliOutput_.remove(ansi); musicCliError_.remove(ansi);
        if(musicCliAction_==QStringLiteral("play") && !musicCliOutput_.isEmpty()) {
            QJsonParseError playError;
            const auto playResponse=QJsonDocument::fromJson(musicCliOutput_.toUtf8(),&playError);
            if(playError.error==QJsonParseError::NoError && playResponse.isObject()) {
                const auto object=playResponse.object();
                const auto code=object.value(QStringLiteral("code"));
                if(code.isDouble() && code.toInt()!=200) {
                    musicCliError_=object.value(QStringLiteral("message")).toString();
                    if(musicCliError_.isEmpty())musicCliError_=QStringLiteral("该歌曲当前无法播放");
                }
            }
        }
        if(musicCliAction_==QStringLiteral("logout")) {
            if(status==QProcess::NormalExit && code==0) {
                musicCliAuthenticated_=false;
                musicCliTracks_.clear(); musicCliPlaybackState_.clear(); musicCliPlaylistId_.clear();
                musicCliPlaylistOffset_=0; musicCliPlaylistTotal_=0; musicCliError_.clear();
            }
        } else if(musicCliAction_==QStringLiteral("state")) {
            QJsonParseError parseError;
            const auto response=QJsonDocument::fromJson(musicCliOutput_.toUtf8(),&parseError);
            if(parseError.error==QJsonParseError::NoError && response.isObject()) {
                const auto state=response.object().value(QStringLiteral("state")).toObject();
                musicCliPlaybackState_={
                    {QStringLiteral("status"),state.value(QStringLiteral("status")).toString()},
                    {QStringLiteral("title"),state.value(QStringLiteral("title")).toString()},
                    {QStringLiteral("position"),state.value(QStringLiteral("position")).toDouble()},
                    {QStringLiteral("duration"),state.value(QStringLiteral("duration")).toDouble()},
                    {QStringLiteral("volume"),state.value(QStringLiteral("volume")).isNull()?-1:state.value(QStringLiteral("volume")).toDouble()},
                    {QStringLiteral("currentIndex"),state.value(QStringLiteral("currentIndex")).toInt()},
                    {QStringLiteral("queueLength"),state.value(QStringLiteral("queueLength")).toInt()}
                };
            }
        } else if(musicCliAction_==QStringLiteral("search") || musicCliAction_==QStringLiteral("recommend") ||
                  musicCliAction_==QStringLiteral("playlistList") || musicCliAction_==QStringLiteral("playlistTracks")) {
            musicCliTracks_.clear();
            QJsonParseError parseError;
            const auto response=QJsonDocument::fromJson(musicCliOutput_.toUtf8(),&parseError);
            if(parseError.error==QJsonParseError::NoError && response.isObject()) {
                    const auto data=response.object().value(QStringLiteral("data"));
                QJsonArray records;
                if(data.isObject()) {
                    const auto object=data.toObject();
                    records=object.value(QStringLiteral("records")).toArray();
                    if(records.isEmpty())records=object.value(QStringLiteral("playlists")).toArray();
                    if(records.isEmpty())records=object.value(QStringLiteral("list")).toArray();
                }
                else if(data.isArray())records=data.toArray();
                for(const auto &value:records) {
                    if(!value.isObject())continue;
                    const auto song=value.toObject();
                    QStringList artistNames;
                    for(const auto &artist:song.value(QStringLiteral("artists")).toArray())
                        if(artist.isObject())artistNames.append(artist.toObject().value(QStringLiteral("name")).toString());
                    auto idString=[](const QJsonValue &id) {
                        if(id.isString())return id.toString();
                        if(id.isDouble())return QString::number(static_cast<qint64>(id.toDouble()));
                        return QString{};
                    };
                    const auto album=song.value(QStringLiteral("album")).toObject();
                    const auto creator=song.value(QStringLiteral("creator")).toObject();
                    const auto recordType=(musicCliAction_==QStringLiteral("recommend") || musicCliAction_==QStringLiteral("playlistTracks"))?QStringLiteral("song"):musicCliSearchType_;
                    auto creatorName=song.value(QStringLiteral("creatorNickName")).toString();
                    if(creatorName.isEmpty())creatorName=creator.value(QStringLiteral("nickname")).toString();
                    musicCliTracks_.append(QVariantMap{
                        {QStringLiteral("name"),song.value(QStringLiteral("name")).toString()},
                        {QStringLiteral("artist"),recordType==QStringLiteral("song")?artistNames.join(QStringLiteral(" / ")):creatorName},
                        {QStringLiteral("album"),album.value(QStringLiteral("name")).toString()},
                        {QStringLiteral("type"),recordType},
                        {QStringLiteral("encryptedId"),song.value(QStringLiteral("id")).toString()},
                        {QStringLiteral("originalId"),idString(song.value(QStringLiteral("originalId")))},
                        {QStringLiteral("duration"),static_cast<qint64>(song.value(QStringLiteral("duration")).toDouble())},
                        {QStringLiteral("trackCount"),static_cast<int>(song.value(QStringLiteral("trackCount")).toDouble())},
                        {QStringLiteral("coverUrl"),song.value(QStringLiteral("coverImgUrl")).toString()},
                        {QStringLiteral("playable"),recordType==QStringLiteral("playlist") || song.value(QStringLiteral("playFlag")).toBool()}
                    });
                }
            }
        }
        if(status!=QProcess::NormalExit || code!=0) {
            if(musicCliError_.isEmpty())musicCliError_=QStringLiteral("ncm-cli command failed (exit %1). Check setup and sign-in.").arg(code);
        }
        emit musicCliChanged();
    });
    connect(&musicCliProcess_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if(error==QProcess::FailedToStart) {
            musicCliError_=QStringLiteral("Could not start ncm-cli. Check Node.js and the CLI installation.");
            emit musicCliChanged();
        }
    });
    connect(&musicPlayback_, &MusicPlayback::changed, this, [this] {
        musicCliError_=musicPlayback_.error();
        emit musicCliChanged();
    });
    connect(&musicPlayback_, &MusicPlayback::ended, this, &SystemTools::musicPlaybackEnded);
    QDir().mkpath(filesRoot());
    connect(&removableStorage_, &RemovableStorage::changed, this, &SystemTools::removableDevicesChanged);
    connect(&removableStorage_, &RemovableStorage::inserted, this, &SystemTools::removableDeviceInserted);
    connect(&removableStorage_, &RemovableStorage::ready, this, &SystemTools::removableDeviceReady);
    connect(&removableStorage_, &RemovableStorage::error, this, &SystemTools::removableDeviceError);
    auto *timer = new QTimer(this); timer->setInterval(5000); connect(timer,&QTimer::timeout,this,&SystemTools::refreshStatus); timer->start();
    connect(&bluetooth_,&QBluetoothLocalDevice::hostModeStateChanged,this,[this](auto) { refreshStatus(); });
    connect(&bluetooth_,&QBluetoothLocalDevice::errorOccurred,this,[this](auto error) {
        log("蓝牙操作失败：" + QString::number(static_cast<int>(error)));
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
QString SystemTools::pinyinDictionary() const {
    static const QString contents = [] {
        QFile file(QStringLiteral(":/pinyin/pinyin_simp.dict.yaml"));
        if (!file.open(QIODevice::ReadOnly)) return QString{};
        return QString::fromUtf8(file.readAll());
    }();
    return contents;
}
QString SystemTools::pinyinPhraseDictionary() const {
    static const QString contents = [] {
        QFile file(QStringLiteral(":/pinyin/phrases.tsv"));
        if (!file.open(QIODevice::ReadOnly)) return QString{};
        return QString::fromUtf8(file.readAll());
    }();
    return contents;
}
void SystemTools::ensurePinyinDictionaries() const {
    if (dictionariesLoaded_) return;
    const_cast<SystemTools *>(this)->loadPinyinDictionaries();
}

void SystemTools::loadPinyinDictionaries() {
    dictionariesLoaded_ = true;
    QHash<QString,int> frequencies;
    QFile frequencyFile(QStringLiteral(":/pinyin/jieba-dict.txt"));
    if(frequencyFile.open(QIODevice::ReadOnly|QIODevice::Text)) {
        QTextStream stream(&frequencyFile);
        while(!stream.atEnd()) {
            const auto fields=stream.readLine().split(QLatin1Char(' '));
            if(fields.size()>1)frequencies.insert(fields[0],fields[1].toInt());
        }
    }
    auto parse = [](const QString &resource, auto &index, bool phraseTable) {
        QFile file(resource);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return;
        QTextStream stream(&file);
        while (!stream.atEnd()) {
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
        }
    };
    parse(QStringLiteral(":/pinyin/pinyin_simp.dict.yaml"), characterPinyin_, false);
    parse(QStringLiteral(":/pinyin/phrases.tsv"), phrasePinyin_, true);
    for(auto it=phrasePinyin_.begin();it!=phrasePinyin_.end();++it)
        for(auto &candidate:it.value())candidate.weight=qMax(1,frequencies.value(candidate.word,1));
    for(auto it=characterPinyin_.begin();it!=characterPinyin_.end();++it)
        for(auto &candidate:it.value())if(frequencies.contains(candidate.word))candidate.weight=frequencies.value(candidate.word);
    for (auto *index : {&characterPinyin_, &phrasePinyin_}) {
        for (auto it=index->begin();it!=index->end();++it) {
            std::stable_sort(it->begin(),it->end(),[](const PinyinCandidate &a,const PinyinCandidate &b){return a.weight>b.weight;});
            if(it->size()>64)it->resize(64);
        }
    }
}
QStringList SystemTools::pinyinCandidates(const QString &input) const {
    ensurePinyinDictionaries();
    QString code=input.toLower();code.remove(QLatin1Char('\''));code.replace(QChar(0x00fc),QLatin1Char('v'));
    if (code.isEmpty() || code.size() > 32) return {};
    struct Path { QString text; double score; };
    QVector<QVector<Path>> lattice(code.size()+1);lattice[0].append({{},0});
    for(int offset=0;offset<code.size();++offset) {
        auto &paths=lattice[offset];
        std::stable_sort(paths.begin(),paths.end(),[](const Path &a,const Path &b){return a.score>b.score;});
        if(paths.size()>48)paths.resize(48);
        for(int length=1;length<=qMin(24,code.size()-offset);++length) {
            const auto syllable=code.mid(offset,length);
            // A53 是顺序小核：避免为每个音节把整张候选表拷贝进临时
            // QVector（value() 返回副本，再 += 追加）。这里直接引用两张
            // 索引表，按原来“词表优先、最多 32 个”的语义遍历。
            const auto phraseIt=phrasePinyin_.constFind(syllable);
            const auto characterIt=characterPinyin_.constFind(syllable);
            const auto &phraseList=phraseIt!=phrasePinyin_.constEnd()?phraseIt.value():QVector<PinyinCandidate>{};
            const auto &characterList=characterIt!=characterPinyin_.constEnd()?characterIt.value():QVector<PinyinCandidate>{};
            for(const auto &path:paths) {
                int taken=0;
                for(const auto *list:{&phraseList,&characterList}) {
                    for(const auto &candidate:*list) {
                        if(taken>=32)break;
                        ++taken;
                        lattice[offset+length].append({path.text+candidate.word,path.score+std::log(double(candidate.weight)+1.0)-std::log(60101967.0)});
                    }
                }
            }
        }
    }
    auto complete=lattice.last();
    for(auto &path:complete)path.score+=std::log1p(settings_.value("imeUsage/"+code+"/"+path.text,0).toInt())*2.0;
    if(complete.isEmpty() && code.size()>1) {
        for(auto it=phrasePinyin_.constBegin();it!=phrasePinyin_.constEnd();++it)
            if(it.key().startsWith(code))for(const auto &candidate:it.value())complete.append({candidate.word,std::log(double(candidate.weight)+1)-it.key().size()*0.1});
    }
    std::sort(complete.begin(), complete.end(), [](const Path &a, const Path &b) { return a.score > b.score; });
    QStringList result;
    QSet<QString> unique;
    for (const auto &path : complete) {
        if (unique.contains(path.text)) continue;
        unique.insert(path.text); result.append(path.text);
        if (result.size() >= 120) break;
    }
    return result;
}
void SystemTools::recordPinyinSelection(const QString &code,const QString &word) {
    if(code.isEmpty()||word.isEmpty())return;
    const auto key="imeUsage/"+code.toLower()+"/"+word;
    settings_.setValue(key,qMin(10000,settings_.value(key,0).toInt()+1));
    if (!settingsSyncTimer_.isActive()) settingsSyncTimer_.start();
}
QString SystemTools::filesRoot() const {
    // Start the file application at the current user's home directory.
    // safePath() still rejects traversal, absolute paths and symlink escapes.
    return QDir::homePath();
}
SystemTools::~SystemTools() {
    pendingSpeech_.clear(); speechTimeout_.stop();
    if (speechSound_ != nullptr) speechSound_->stop();
    if (!speechWavePath_.isEmpty()) QFile::remove(speechWavePath_);
    speechProcess_.disconnect(this);
    if (speechProcess_.state()!=QProcess::NotRunning) {
        speechProcess_.kill(); speechProcess_.waitForFinished(1000);
    }
    if(musicCliProcess_.state()!=QProcess::NotRunning) {
        musicCliProcess_.kill(); musicCliProcess_.waitForFinished(1000);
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
    QFile file(":/icons/material/light/"+icon+".svg");
    if(!file.exists())file.setFileName(":/icons/material/dark/"+icon+".svg");
    if(!file.exists())file.setFileName(":/icons/material/light/extension.svg");
    if(!file.open(QIODevice::ReadOnly))return {};
    QString svg=QString::fromUtf8(file.readAll());
    static const QRegularExpression paint("(fill|stroke)=\"#[0-9a-fA-F]{3,8}\"");
    svg.replace(paint,QString("\\1=\"%1\"").arg(white?"#ffffff":"#000000"));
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
    if (!url.isLocalFile()) { log("壁纸必须是本机图片文件");return false; }
    const auto path=QFileInfo(url.toLocalFile()).canonicalFilePath();
    QImageReader reader(path);
    const auto size=reader.size();
    if (path.isEmpty() || !reader.canRead() || !size.isValid() || qint64(size.width())*size.height()>100000000) {
        log("无法设置壁纸：图片无效或尺寸过大");return false;
    }
    reader.setAutoTransform(true);
    reader.setScaledSize(size.scaled(QSize(3840,2160),Qt::KeepAspectRatio));
    if (reader.read().isNull()) { log("无法设置壁纸："+reader.errorString());return false; }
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
    if (path.isEmpty()) { log("壁纸文件路径无效");return false; }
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
        log("创建失败：路径无效或文件已存在：" + relative); return false;
    }
    const bool ok = file.write(bytes) == bytes.size();
    file.close();
    if (!ok) QFile::remove(path);
    log((ok ? "已创建文件：" : "创建文件失败：") + relative);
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
    if (path.isEmpty() || data.size() > 65536) { log("保存失败：路径无效或文本超过 64 KiB"); return false; }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) { log("保存失败：" + file.errorString()); return false; }
    log("已保存：" + relative); return true;
}
bool SystemTools::makeDirectory(const QString &relative) {
    const auto path = safePath(relative, true); const bool ok = !path.isEmpty() && QDir().mkdir(path);
    log((ok ? "已创建目录：" : "创建目录失败：") + relative); return ok;
}
bool SystemTools::rename(const QString &from, const QString &to) {
    const auto source = safePath(from), target = safePath(to, true);
    const bool ok = !source.isEmpty() && !target.isEmpty() && !QFileInfo::exists(target) && QDir().rename(source, target);
    log((ok ? "已重命名：" : "重命名失败：") + from); return ok;
}
bool SystemTools::remove(const QString &relative) {
    const auto path = safePath(relative);
    const bool ok = !path.isEmpty() && (QFileInfo(path).isDir() ? QDir().rmdir(path) : QFile::remove(path));
    log((ok ? "已删除：" : "删除失败（目录必须为空）：") + relative); return ok;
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
    if (path.isEmpty() || !QFileInfo(path).isFile()) { log("无法打开：文件路径无效"); return false; }
    const bool opened = QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    log(opened ? "已调用系统默认应用：" + relative : "系统默认应用打开失败：" + relative);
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
    if (!fliteReady(id)) { log(QStringLiteral("语音音色不可用：") + id); return; }
    if (voiceId() == id) return;
    settings_.setValue("ttsVoice", id);
    settings_.sync();
    log(QStringLiteral("语音播报已切换到 ") + voiceDisplayName(id));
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
    log(enabled ? QStringLiteral("已开启语音播报测试模式") : QStringLiteral("已关闭语音播报测试模式"));
    emit voiceChanged();
}
void SystemTools::speakWithVoice(const QString &text, const QString &id) {
    if (!settings_.value("speech", true).toBool()) return;
    const QString trimmed = truncateForSpeech(text);
    if (trimmed.trimmed().isEmpty()) return;
    if (!fliteReady(id)) { log(QStringLiteral("语音音色不可用：") + id); return; }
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
    speakWithVoice(QStringLiteral("你好，这是当前音色试听效果。"), id);
}
bool SystemTools::speechReady() const { return fliteReady(voiceId()); }

void SystemTools::speak(const QString &s) {
    if (!settings_.value("speech",true).toBool() || s.trimmed().isEmpty()) return;
    const QString text = truncateForSpeech(s);
    if ((containsHan(text) || !englishVoiceFile().isEmpty()) && fliteReady(voiceId())) {
        pendingSpeech_ = text; startPendingSpeech(); return;
    }
    if (!speechProgram_.isEmpty()) { pendingSpeech_ = text; startPendingSpeech(); return; }
    if (qtChineseVoice_) {
        setSpeechActive(true);
        speech_.say(text);
        if (speech_.state() == QTextToSpeech::Error || speech_.state() == QTextToSpeech::Ready) setSpeechActive(false);
        return;
    }
    log("中文语音引擎不可用：缺少 flite 音色或 espeak-ng");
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
    log(id.isEmpty() ? QStringLiteral("播报输出跟随系统") : QStringLiteral("播报输出已选择 ") + audioOutputName());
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
    log(QStringLiteral("语音输出切换到 ") + output.description());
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
    bool online=false,wifi=false;
    for (const auto &nic:QNetworkInterface::allInterfaces()) {
        if (!(nic.flags()&QNetworkInterface::IsUp) || !(nic.flags()&QNetworkInterface::IsRunning) || (nic.flags()&QNetworkInterface::IsLoopBack)) continue;
        bool addressed=false;
        for(const auto &address:nic.addressEntries()) if(!address.ip().isNull() && !address.ip().isLoopback() && !address.ip().isLinkLocal()) addressed=true;
        online=online||addressed;
        if(nic.type()==QNetworkInterface::Ieee80211) wifi=wifi||addressed;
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
    deviceStatus_={{"networkOnline",online},{"wifiConnected",wifi},
        {"hotspotActive",hotspotActive_},{"hotspotKnown",hotspotKnown_},
        {"networkLabel",wifi?"Wi-Fi 已连接":online?"网络接口已连接":"网络未连接"},
        {"bluetoothAvailable",bluetooth_.isValid()},
        {"bluetoothOn",bluetooth_.isValid() && bluetoothState!=QBluetoothLocalDevice::HostPoweredOff},
        {"batteryPresent",battery>=0},{"batteryPercent",battery},{"batteryState",batteryState},
        {"externalPower",externalPower},{"externalPowerType",externalPowerType},{"powerMode",powerMode},
        {"memoryLabel",total>0?QString("%1 / %2 GiB").arg((total-available)/1048576.0,0,'f',1).arg(total/1048576.0,0,'f',1):QString("未检测到")},
        {"storageLabel",storage.isValid()?QString("可用 %1 GiB").arg(storage.bytesAvailable()/1073741824.0,0,'f',1):QString("未检测到")}};
    emit changed();
    if (!hotspotBusy_ && !hotspotQueryBusy_) queryHotspot();
}
void SystemTools::setBluetoothEnabled(bool enabled) {
    if(!bluetooth_.isValid()) {log("未检测到蓝牙适配器");return;}
    if(enabled) bluetooth_.powerOn();else bluetooth_.setHostMode(QBluetoothLocalDevice::HostPoweredOff);
    log(enabled?"已请求开启蓝牙":"已请求关闭蓝牙");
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

void SystemTools::scanWifi() {
    if (wifiScanning_) return;
    wifiScanning_ = true;
    emit wifiScanningChanged();
    auto *process = new QProcess(this);
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, process](int, QProcess::ExitStatus) {
        QStringList out;
        for (const QByteArray &line : process->readAllStandardOutput().split('\n')) {
            const QString ssid = QString::fromUtf8(line).trimmed();
            if (ssid.isEmpty() || out.contains(ssid)) continue;
            out.append(ssid);
        }
        process->deleteLater();
        wifiScanning_ = false;
        emit wifiScanningChanged();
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
                                            QStringLiteral("SSID"), QStringLiteral("device"),
                                            QStringLiteral("wifi"), QStringLiteral("list")});
}

void SystemTools::connectWifi(const QString &ssid, const QString &password) {
    if (wifiConnecting_ || ssid.trimmed().isEmpty()) return;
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

int SystemTools::adviceTimeoutMs() const
{
    QSettings settings;
    return settings.value(QStringLiteral("advice/timeoutMs"), 15000).toInt();
}

void SystemTools::setAdviceTimeoutMs(int value)
{
    const int bounded = qBound(5000, value, 60000);
    QSettings settings;
    settings.setValue(QStringLiteral("advice/timeoutMs"), bounded);
    emit adviceTimeoutMsChanged();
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
        log("当前模块会话仍需要热点，暂不关闭");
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
            log(enabled ? "热点已开启" : "热点已关闭");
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
                if (*timedOut) log("热点操作超时，请检查NetworkManager");
                else if (known && active==enabled) log(enabled?"热点已开启":"热点已关闭");
                else log("热点操作未完成："+(error.isEmpty()?QString(code?"NetworkManager返回失败":"无法确认实际状态"):error.left(240)));
                refreshStatus();
                if (done) done(known && active == enabled, active);
                QTimer::singleShot(0, this, &SystemTools::processHotspotLeaseRequests);
            });
        });
        connect(p,&QProcess::errorOccurred,this,[this,p,done,enabled](auto error) {
            if(error!=QProcess::FailedToStart)return;
            hotspotBusy_=false;emit changed();log("热点进程无法启动："+p->errorString());p->deleteLater();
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
    if (command.isEmpty()) { log("拒绝未知电源操作"); return; }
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
            if (exitCode==0) log(command=="poweroff"?"已向系统提交关机请求":"已向系统提交重启请求");
            else log("电源操作失败（sudo/systemctl权限不足或系统拒绝）："+
                     (error.isEmpty()?QString("退出码 %1").arg(exitCode):error));
            process->deleteLater();
        });
    connect(process, &QProcess::errorOccurred, this, [this,process,timeout](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        timeout->stop(); powerActionBusy_=false; emit changed();
        log("无法启动sudo，未执行电源操作"); process->deleteLater();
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
        hotspotKnown_=ok;hotspotActive_=ok && names.contains("pi-module-ap");
        hotspotQueryBusy_=false;
        deviceStatus_["hotspotActive"]=hotspotActive_;deviceStatus_["hotspotKnown"]=hotspotKnown_;
        emit changed();p->deleteLater();if(done)done(hotspotKnown_,hotspotActive_);
    };
    connect(p,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[finish](int code,auto) {finish(code==0);});
    connect(p,&QProcess::errorOccurred,this,[finish](auto error) {if(error==QProcess::FailedToStart)finish(false);});
    QTimer::singleShot(5000,p,[p] {if(p->state()!=QProcess::NotRunning)p->kill();});
    p->start("nmcli",{"-t","-f","NAME","connection","show","--active"});
}
