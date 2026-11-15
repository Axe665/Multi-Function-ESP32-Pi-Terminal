#include "ViperBrowserController.h"

#include "BrowserApplication.h"
#include "BookmarkManager.h"
#include "BookmarkNode.h"
#include "AdBlockManager.h"
#include "HistoryManager.h"
#include "URLRecord.h"
#include "URL.h"
#include "AdBlockModel.h"
#include "SearchEngineManager.h"
#include "RequestInterceptor.h"

#include "core/NetworkGate.h"

#include <QtWebEngineQuick/qquickwebengineprofile.h>
#include <QWebEngineCookieStore>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QFile>
#include <QFileInfo>

#include <QUrlQuery>
#include <QStandardPaths>
#include <QDir>

namespace {
const QMap<QString, BrowserSetting> preferenceKeys{
    {"homePage", BrowserSetting::HomePage}, {"startupMode", BrowserSetting::StartupMode},
    {"newTabPage", BrowserSetting::NewTabPage}, {"javascript", BrowserSetting::EnableJavascript},
    {"popups", BrowserSetting::EnableJavascriptPopups}, {"images", BrowserSetting::AutoLoadImages},
    {"cookies", BrowserSetting::EnableCookies}, {"thirdPartyCookies", BrowserSetting::EnableThirdPartyCookies},
    {"sessionCookies", BrowserSetting::CookiesDeleteWithSession},
    {"doNotTrack", BrowserSetting::SendDoNotTrack},
    {"adBlock", BrowserSetting::AdBlockPlusEnabled},
    {"backgroundTabs", BrowserSetting::OpenAllTabsInBackground}, {"smoothScroll", BrowserSetting::ScrollAnimatorEnabled},
    {"historyPolicy", BrowserSetting::HistoryStoragePolicy}, {"downloadDirectory", BrowserSetting::DownloadDir},
    {"askDownload", BrowserSetting::AskWhereToSaveDownloads}, {"standardFont", BrowserSetting::StandardFont},
    {"fixedFont", BrowserSetting::FixedFont}, {"fontSize", BrowserSetting::StandardFontSize},
    {"fixedFontSize", BrowserSetting::FixedFontSize}
};

// 会话文件上限。quick-session.json 是纯本地可写文件，读之前先卡大小，
// 免得一个被写坏的巨大文件把 UI 启动路径拖住。
constexpr qint64 maxSessionFileSize = 256 * 1024;

// P2-13：guestId 会被直接拼进文件系统路径。activeUserId 目前由 SessionManager
// 生成（受控），但这里不打算依赖上游的校验：只放行字母/数字/'-'/'_'，
// '/'、'..'、'.' 等一律拒绝。
QString sanitizeGuestId(const QString &id)
{
    const QString trimmed = id.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 64)
        return {};
    for (const QChar c : trimmed) {
        if (!(c.isLetterOrNumber() || c == QLatin1Char('-') || c == QLatin1Char('_')))
            return {};
    }
    return trimmed;
}

// P1-5：判断输入是不是「带了显式 scheme」。
// 注意 host:port（example.com:8080、localhost:3000、127.0.0.1:80）不是 scheme，
// 否则裸域名带端口会被误判成未知协议而整条拒绝。
bool looksLikeScheme(const QString &s)
{
    const int colon = s.indexOf(QLatin1Char(':'));
    if (colon <= 0 || colon > 15)
        return false;
    const QString head = s.left(colon);
    if (head.contains(QLatin1Char('.')) || head.startsWith(QLatin1String("localhost"), Qt::CaseInsensitive))
        return false;
    for (int i = 0; i < head.size(); ++i) {
        const QChar c = head.at(i);
        const bool valid = (i == 0) ? c.isLetter()
                                    : (c.isLetterOrNumber() || c == QLatin1Char('+')
                                       || c == QLatin1Char('-') || c == QLatin1Char('.'));
        if (!valid)
            return false;
    }
    return true;
}
}

ViperBrowserController::ViperBrowserController(QObject *parent)
    : QObject(parent), browser_(new BrowserApplication(nullptr, this))
{
    bookmarks_ = qobject_cast<BookmarkManager *>(browser_->getService(QStringLiteral("BookmarkManager")));
    if (bookmarks_)
        connect(bookmarks_, &BookmarkManager::bookmarksChanged, this, &ViperBrowserController::bookmarksChanged);
    if (auto *history=qobject_cast<HistoryManager *>(browser_->getService(QStringLiteral("HistoryManager")))) {
        connect(history,&HistoryManager::pageVisited,this,[this]{emit historyChanged();});
        connect(history,&HistoryManager::historyCleared,this,&ViperBrowserController::historyChanged);
    }
    connect(browser_->getSettings(),&Settings::settingChanged,this,[this](BrowserSetting setting,const QVariant &){
        Q_UNUSED(setting);
        configureProfile(profile());
        configureProfile(privateProfile_);
        emit browserSettingsChanged();
    });
    auto *filterModel = browser_->getAdBlockManager()->getModel();
    auto filterChanged = [this] { emit subscriptionsChanged(); };
    connect(filterModel, &QAbstractItemModel::dataChanged, this, filterChanged);
    connect(filterModel, &QAbstractItemModel::rowsInserted, this, filterChanged);
    connect(filterModel, &QAbstractItemModel::rowsRemoved, this, filterChanged);
    connect(filterModel, &QAbstractItemModel::modelReset, this, filterChanged);
    auto &search = SearchEngineManager::instance();
    connect(&search, &SearchEngineManager::engineAdded, this, [this] { emit searchEnginesChanged(); });
    connect(&search, &SearchEngineManager::engineRemoved, this, [this] { emit searchEnginesChanged(); });
    connect(&search, &SearchEngineManager::defaultEngineChanged, this, [this] { emit searchEnginesChanged(); });

    // P2-11：宿主注入 gate 之前按「未授权」处理（fail-closed）。
    // TerminalApplication::initialize() 里会注入真实 gate
    // （TerminalApplication.cpp:414），之后的每次 changed 都按真实策略重算。
    applyNetworkGate();
}

ViperBrowserController::~ViperBrowserController() = default;

QString ViperBrowserController::guestBasePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/guest-web");
}

// P3-14：快捷会话是「应用配置」，不是「Web 引擎 profile 数据」。
// 原来它写在 profileStoragePath()（Chromium 的存储目录）里，一旦用户清空浏览器
// 数据/重置 profile 就一起被删；而且 Chromium 会把它当成无关文件忽略，语义也不对。
QString ViperBrowserController::sessionFilePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
           + QStringLiteral("/viper-browser/quick-session.json");
}

void ViperBrowserController::ensurePrivateDir(const QString &path) const
{
    if (path.isEmpty())
        return;
    if (!QDir().mkpath(path)) {
        qWarning("browser profile: 无法创建目录 %s", qPrintable(path));
        return;
    }
    // 访客目录与配置目录里是未加密的会话数据，权限收到 0700（默认会是 0755，
    // 同机其它用户能列目录、读到 JSON）。
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

void ViperBrowserController::setLastError(const QString &code, const QString &message)
{
    if (lastErrorCode_ == code && lastError_ == message)
        return;
    lastErrorCode_ = code;
    lastError_ = message;
    emit lastErrorChanged();
}

void ViperBrowserController::clearLastError()
{
    setLastError(QString(), QString());
}

void ViperBrowserController::setGuestProfile(bool guest, const QString &guestId)
{
    auto *target = profile();
    if (!target) return;

    // P0-1（最要命的一条）：TerminalApplication 把本函数挂在
    // SessionManager::changed 上，而 lock()/unlock()/login()/logout() 全都会 emit
    // changed。锁屏并不会改变 isGuest()/activeUserId()，所以「会话身份没变」时
    // 必须直接返回 —— 既不清 cookie，也不删访客目录。
    // 原实现每次 changed 都 deleteAllCookies()，用户锁一次屏就被所有网站登出。
    if (guest == guestActive_ && guestId == guestId_)
        return;

    const QString base = guestBasePath();
    if (guest) {
        // P2-13：guestId 直接拼路径，先过滤 / 与 ..。
        const QString safeId = sanitizeGuestId(guestId);
        if (safeId.isEmpty()) {
            // 参数非法：不更新 guestActive_/guestId_，保持与真实状态一致，
            // 免得下次真正的切换被误判成「身份没变」而整段逻辑被跳过。
            qWarning("browser profile: 拒绝非法的 guestId，保持当前 profile 不变");
            return;
        }
        guestActive_ = true;
        guestId_ = guestId;
        // P0-2 隔离钩子：上游书签/历史没有用户维度，只能靠这个标记做到
        // 「访客读不到、也写不进主用户的数据」。
        guestSession_ = true;
        sessionUserId_ = safeId;

        const QString dir = base + QLatin1Char('/') + safeId;
        if (profileUsed_) {
            // P0-4a：Qt 要求 setPersistentStoragePath()/setCachePath() 在任何 page
            // 创建之前调用；浏览器已经跑起来之后再调会被**静默忽略**（不报错、
            // 也不生效）。所以这里不要再改路径制造「看起来切了」的假象，
            // 只做能做的：清 cookie + 清还清得掉的 web 存储，并明确警告。
            target->cookieStore()->deleteAllCookies();
            purgeGuestWebStorage(dir);
            qWarning("browser profile: 浏览器已运行，无法在运行中把存储切到访客目录 %s；"
                     "已清除 cookie，但 localStorage/IndexedDB 等仍与主用户共用，"
                     "需要重启浏览器才能完全隔离（sessionUser=%s）",
                     qPrintable(dir), qPrintable(sessionUserId_));
            return;
        }

        ensurePrivateDir(dir + QStringLiteral("/storage"));
        ensurePrivateDir(dir + QStringLiteral("/cache"));
        ensurePrivateDir(dir + QStringLiteral("/downloads"));
        target->setPersistentStoragePath(dir + QStringLiteral("/storage"));
        target->setCachePath(dir + QStringLiteral("/cache"));
        target->setDownloadPath(dir + QStringLiteral("/downloads"));
        // 访客不继承任何持久 cookie：先把现有 store 清掉，避免上一个用户的书签态泄漏。
        // cookies_ 列表由 cookieStore 的 cookieRemoved 信号更新，这里不再手动 emit。
        target->cookieStore()->deleteAllCookies();
        qInfo("browser profile: guest at %s (sessionUser=%s)",
              qPrintable(dir), qPrintable(sessionUserId_));
    } else {
        // 能走到这里说明上一次确实是访客（函数开头的比较已经保证了这一点）。
        // 只有「访客 → 主用户/退出」才需要清 cookie、删访客目录（P0-1）。
        guestActive_ = false;
        guestId_.clear();
        guestSession_ = false;
        sessionUserId_.clear();

        target->cookieStore()->deleteAllCookies();

        if (profileUsed_) {
            qWarning("browser profile: 浏览器已运行，存储路径仍停留在访客目录，"
                     "需要重启浏览器才能回到主用户存储");
        } else {
            // P0-4b：**不能**传空串。空串会让 Qt 漂到它自己的默认目录，
            // 与 QML 里 persistentStoragePath: viperBrowser.profileStoragePath()
            // 配的 .../viper-browser 不一致，下次启动会读到另一份 profile 数据。
            target->setPersistentStoragePath(profileStoragePath());
            target->setCachePath(profileCachePath());
            target->setDownloadPath(downloadDirectory());
            qInfo("browser profile: back to default (%s)", qPrintable(profileStoragePath()));
        }

        // 访客目录整棵删掉：退出即清理，不等到下次开机。
        QDir(base).removeRecursively();
    }
}

void ViperBrowserController::purgeGuestWebStorage(const QString &guestDir)
{
    auto *target = profile();
    if (!target || guestDir.isEmpty())
        return;
    const QString cleanGuest = QDir::cleanPath(guestDir);
    // 只有当当前 profile 的持久存储目录**确实是**这个访客目录时才敢删这些子目录。
    // 否则 persistentStoragePath 还指着主用户的目录，删掉 localStorage/IndexedDB
    // 就是毁主用户数据 —— 那不是隔离，是数据丢失。
    if (QDir::cleanPath(target->persistentStoragePath()) != cleanGuest)
        return;
    const QStringList webStorageDirs{
        QStringLiteral("Local Storage"), QStringLiteral("Session Storage"),
        QStringLiteral("IndexedDB"), QStringLiteral("Service Worker"),
        QStringLiteral("Cache"), QStringLiteral("GPUCache")
    };
    for (const QString &name : webStorageDirs)
        QDir(cleanGuest + QLatin1Char('/') + name).removeRecursively();
}

QQuickWebEngineProfile *ViperBrowserController::profile() const
{
    return browser_->quickProfile();
}

bool ViperBrowserController::profileReady() const
{
    return browser_->quickProfile()!=nullptr;
}

void ViperBrowserController::appendBookmarks(QVariantList &items, const BookmarkNode *node) const
{
    if (!node)
        return;
    if (node->getType() == BookmarkNode::Bookmark) {
        items.append(QVariantMap{{QStringLiteral("title"), node->getName()},
                                 {QStringLiteral("url"), node->getURL().toString()}});
        return;
    }
    for (int i = 0; i < node->getNumChildren(); ++i)
        appendBookmarks(items, node->getNode(i));
}

QVariantList ViperBrowserController::bookmarks() const
{
    QVariantList items;
    // P0-2 隔离钩子：上游 BookmarkManager 没有用户维度（BookmarkNode/数据库表
    // 都没有 userId 列，也没有按用户切库的接口），共享一份 ~/.config/Vaccarelli
    // 下的库。这里只能做到「访客态不读主用户的书签」，做不到按用户分库。
    if (guestSession_)
        return items;
    if (bookmarks_)
        appendBookmarks(items, bookmarks_->getRoot());
    return items;
}

QString ViperBrowserController::downloadDirectory() const
{
    const QString configured = browser_->getSettings()->getValue(BrowserSetting::DownloadDir).toString();
    const QString configuredPath = configured.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) : configured;
    if (configuredPath.isEmpty())
        return {};
    const QString path = QDir::cleanPath(QFileInfo(configuredPath).absoluteFilePath());
    if (!QDir(path).exists() && !QDir().mkpath(path))
        return {};
    const QFileInfo info(path);
    return info.isDir() && info.isWritable() ? info.absoluteFilePath() : QString{};
}

// P3-14：查询类接口不再有 mkpath 副作用。
// 原来 profileStoragePath()/profileCachePath() 在 getter 里建目录，于是 QML
// 每次读属性都会碰一次文件系统，纯查询变成有副作用的操作。目录现在由
// attachProfile()/saveSession() 显式 ensurePrivateDir()。
QString ViperBrowserController::profileStoragePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)+QStringLiteral("/viper-browser");
}

QString ViperBrowserController::profileCachePath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation)+QStringLiteral("/viper-browser");
}

bool ViperBrowserController::attachProfile(QObject *object)
{
    auto *quickProfile=qobject_cast<QQuickWebEngineProfile *>(object);
    if(!quickProfile)return false;
    const bool wasReady=profileReady();
    browser_->attachQuickProfile(quickProfile);

    // P2-10：每次 attach 都重连 cookieStore（先断开旧的）。
    // 原来只在 !wasReady 时连接，换过 profile 之后 cookies_ 列表就再也不会更新，
    // 而新 profile 的 cookieRemoved 也没有任何处理者。
    if (cookieAddedConnection_)
        QObject::disconnect(cookieAddedConnection_);
    if (cookieRemovedConnection_)
        QObject::disconnect(cookieRemovedConnection_);
    if (!cookies_.isEmpty()) {
        cookies_.clear();
        emit cookiesChanged();
    }

    auto *store = quickProfile->cookieStore();
    cookieAddedConnection_ = connect(store, &QWebEngineCookieStore::cookieAdded, this, [this](const QNetworkCookie &cookie) {
        for (auto &existing : cookies_) {
            if (existing.hasSameIdentifier(cookie)) { existing = cookie; emit cookiesChanged(); return; }
        }
        cookies_.append(cookie);
        emit cookiesChanged();
    });
    cookieRemovedConnection_ = connect(store, &QWebEngineCookieStore::cookieRemoved, this, [this](const QNetworkCookie &cookie) {
        for (qsizetype i = cookies_.size(); i-- > 0;)
            if (cookies_[i].hasSameIdentifier(cookie)) cookies_.removeAt(i);
        emit cookiesChanged();
    });
    store->loadAllCookies();

    // P0-4：从这一刻起 Chromium 的存储路径已经锁定，setGuestProfile() 不能再改路径。
    profileUsed_ = true;
    ensurePrivateDir(profileStoragePath());
    ensurePrivateDir(profileCachePath());

    configureProfile(quickProfile);
    emit browserSettingsChanged();
    if(!wasReady)emit profileReadyChanged();
    return browser_->quickProfile()==quickProfile;
}

QVariantMap ViperBrowserController::preferences() const
{
    QVariantMap result;
    for (auto it = preferenceKeys.cbegin(); it != preferenceKeys.cend(); ++it)
        result.insert(it.key(), browser_->getSettings()->getValue(it.value()));
    return result;
}

bool ViperBrowserController::setPreference(const QString &key, const QVariant &value)
{
    const auto it = preferenceKeys.constFind(key);
    if (it == preferenceKeys.cend()) return false;
    if ((key == "startupMode" && (value.toInt() < 0 || value.toInt() > 3)) ||
        (key == "newTabPage" && (value.toInt() < 0 || value.toInt() > 2)) ||
        ((key == "fontSize" || key == "fixedFontSize") && (value.toInt() < 6 || value.toInt() > 72))) return false;

    // P2-13：homePage 的值会被直接塞进 WebEngineView 的地址栏，必须校验 scheme。
    // 原来接受任意字符串：一条 "file:///etc/passwd" 或 "javascript:..." 设置项
    // 就等于把首页变成任意代码/本地文件执行入口。
    if (key == QLatin1String("homePage")) {
        const QString home = value.toString().trimmed();
        if (!home.isEmpty()) {
            const QUrl homeUrl = QUrl::fromUserInput(home);
            if (!homeUrl.isValid() || (homeUrl.scheme() != QLatin1String("http")
                                       && homeUrl.scheme() != QLatin1String("https")))
                return false;
        }
    }

    browser_->getSettings()->setValue(it.value(), value);
    // 这里**不**额外 emit browserSettingsChanged：Settings::setValue() 在值真的
    // 变化时会 emit settingChanged，而构造函数已经把该信号转发成
    // configureProfile() + browserSettingsChanged()。再发一次就是同一路径双发；
    // 值没变时上游不发信号，UI 本来也无需刷新。
    return true;
}

// 浏览器的联网门控：命中「总开关关闭」或「浏览器联网关闭」时，
// 让 Viper 的 RequestInterceptor 把**所有**请求就地取消。
//
// 用 permits() 而不是 allow()：allow() 被拒时会 emit changed，而这个槽本身
// 就挂在 changed 上，会无限递归。
void ViperBrowserController::applyNetworkGate()
{
    // P2-11：fail-closed。原来 gate_ 为空时 blocked = false，等于把「没有门控」
    // 当成「全开允许」；宿主忘记注入、或注入之前的那段时间，浏览器可以任意联网。
    // 没有 gate 就是「未授权」。
    const bool blocked = !gate_ || !gate_->permits(NetworkGate::Purpose::Browser);
    RequestInterceptor::setNetworkBlocked(blocked);
}

void ViperBrowserController::setNetworkGate(NetworkGate *gate)
{
    if (gate_ == gate) return;

    // P2-11：换 gate 时必须断开旧连接。否则旧 gate 的 changed 仍会改写这个
    // 全局开关，两个 gate 抢着设置同一个 atomic。
    if (gateConnection_)
        QObject::disconnect(gateConnection_);
    gateConnection_ = QMetaObject::Connection();

    gate_ = gate;

    // 换 gate 的瞬间先主动 fail-closed 一次：在新 gate 的首次判定到达之前不放行，
    // 避免出现一段「既没有旧门控、新门控又还没评估」的窗口。
    RequestInterceptor::setNetworkBlocked(true);

    if (gate_)
        gateConnection_ = QObject::connect(gate_, &NetworkGate::changed, this, [this] { applyNetworkGate(); });
    applyNetworkGate();
}

void ViperBrowserController::configureProfile(QQuickWebEngineProfile *target)
{
    if (!target) return;
    const auto prefs = preferences();
    target->setPersistentCookiesPolicy(prefs.value("sessionCookies").toBool() ?
        QQuickWebEngineProfile::NoPersistentCookies : QQuickWebEngineProfile::AllowPersistentCookies);
    target->setDownloadPath(downloadDirectory());
    // Cookie filters execute on Chromium's IO thread: capture an immutable snapshot,
    // never read QSettings or a UI QObject from the callback.
    const bool enabled = prefs.value("cookies").toBool();
    const bool thirdParty = prefs.value("thirdPartyCookies").toBool();
    target->cookieStore()->setCookieFilter([enabled, thirdParty](const QWebEngineCookieStore::FilterRequest &request) {
        return enabled && (thirdParty || !request.thirdParty);
    });
}

QVariantList ViperBrowserController::cookies() const
{
    QVariantList result;
    for (const auto &cookie : cookies_)
        result.append(QVariantMap{{"name", QString::fromUtf8(cookie.name())}, {"domain", cookie.domain()},
            {"path", cookie.path()}, {"secure", cookie.isSecure()}, {"httpOnly", cookie.isHttpOnly()},
            {"expires", cookie.expirationDate()}, {"raw", QString::fromUtf8(cookie.toRawForm())}});
    return result;
}

bool ViperBrowserController::setCookie(const QString &rawCookie, const QUrl &origin)
{
    auto *target = profile();
    if (!target || (origin.scheme() != "https" && origin.scheme() != "http")) return false;
    const auto parsed = QNetworkCookie::parseCookies(rawCookie.toUtf8());
    if (parsed.size() != 1 || parsed.first().name().isEmpty()) return false;
    const QNetworkCookie cookie = parsed.first();

    // P2-13：cookie 的 Domain 必须能覆盖 origin，否则任何页面都能借这个入口
    // 往别的站点种 cookie（cookie tossing / 会话固定）。
    // 空 Domain 表示 host-only，由 Qt 按 origin 处理，直接放行。
    if (!cookie.domain().isEmpty()) {
        QString cookieDomain = cookie.domain().toLower();
        while (cookieDomain.startsWith(QLatin1Char('.')))
            cookieDomain.remove(0, 1);
        const QString host = origin.host().toLower();
        if (!host.isEmpty() && host != cookieDomain) {
            // host 必须是 cookieDomain 的子域：evil-example.com 不能被 example.com 覆盖。
            if (!host.endsWith(QLatin1Char('.') + cookieDomain))
                return false;
        }
    }

    target->cookieStore()->setCookie(cookie, origin);
    return true;
}

void ViperBrowserController::deleteCookie(int index)
{
    if (profile() && index >= 0 && index < cookies_.size()) profile()->cookieStore()->deleteCookie(cookies_[index]);
}

void ViperBrowserController::clearCookies() { if (profile()) profile()->cookieStore()->deleteAllCookies(); }
void ViperBrowserController::clearCache() { if (profile()) profile()->clearHttpCache(); }

QVariantList ViperBrowserController::subscriptions() const
{
    QVariantList result;
    auto *model = browser_->getAdBlockManager()->getModel();
    for (int row = 0; row < model->rowCount(); ++row)
        result.append(QVariantMap{{"name", model->data(model->index(row, 1))},
            {"enabled", model->data(model->index(row, 0), Qt::CheckStateRole).toInt() == Qt::Checked},
            {"updated", model->data(model->index(row, 2))}, {"url", model->data(model->index(row, 3))}});
    return result;
}

bool ViperBrowserController::installSubscription(const QUrl &url)
{
    // P2-12：原来这几种失败都是静默的（函数返回 void，UI 上什么都看不到）。
    if (!browser_->getSettings()->getValue(BrowserSetting::AdBlockPlusEnabled).toBool()) {
        setLastError(QStringLiteral("adblock-disabled"), QStringLiteral("广告过滤已关闭，无法安装订阅"));
        return false;
    }
    if (!url.isValid() || (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http"))) {
        setLastError(QStringLiteral("subscription-invalid-url"), QStringLiteral("订阅地址必须是 http/https"));
        return false;
    }
    auto *manager = browser_->getAdBlockManager();
    auto *model = manager->getModel();
    for (int row = 0; row < model->rowCount(); ++row) {
        if (model->data(model->index(row, 3)).toString() == url.toString()) {
            setLastError(QStringLiteral("subscription-duplicate"), QStringLiteral("订阅已存在"));
            return false;
        }
    }
    // 上游 installSubscription() 是异步下载，这里返回 true 表示「已受理」，
    // 真正的结果由 AdBlockModel 的行插入信号体现（已连到 subscriptionsChanged）。
    manager->installSubscription(url);
    clearLastError();
    return true;
}

bool ViperBrowserController::updateSubscriptions()
{
    // 上游 updateSubscriptions() 在 m_enabled == false 时第一行就 return（静默无操作），
    // 所以先在这里判一次并给出可读错误码，而不是让 UI 以为「更新成功」。
    if (!browser_->getSettings()->getValue(BrowserSetting::AdBlockPlusEnabled).toBool()) {
        setLastError(QStringLiteral("adblock-disabled"), QStringLiteral("广告过滤已关闭，无需更新订阅"));
        return false;
    }
    auto *model = browser_->getAdBlockManager()->getModel();
    if (model->rowCount() == 0) {
        setLastError(QStringLiteral("subscription-empty"), QStringLiteral("还没有任何订阅规则可更新"));
        return false;
    }
    browser_->getAdBlockManager()->updateSubscriptions();
    clearLastError();
    return true;
}

bool ViperBrowserController::toggleSubscription(int row)
{
    auto *model = browser_->getAdBlockManager()->getModel();
    if (row < 0 || row >= model->rowCount()) {
        setLastError(QStringLiteral("subscription-out-of-range"), QStringLiteral("订阅行号越界"));
        return false;
    }
    const bool ok = model->setData(model->index(row, 0), {}, Qt::CheckStateRole);
    if (!ok)
        setLastError(QStringLiteral("subscription-toggle-failed"), QStringLiteral("切换订阅状态失败"));
    else
        clearLastError();
    return ok;
}

bool ViperBrowserController::removeSubscription(int row)
{
    auto *model = browser_->getAdBlockManager()->getModel();
    if (row < 0 || row >= model->rowCount()) {
        setLastError(QStringLiteral("subscription-out-of-range"), QStringLiteral("订阅行号越界"));
        return false;
    }
    const bool ok = model->removeRows(row, 1);
    if (!ok)
        setLastError(QStringLiteral("subscription-remove-failed"), QStringLiteral("删除订阅失败"));
    else
        clearLastError();
    return ok;
}

bool ViperBrowserController::attachPrivateProfile(QObject *object)
{
    auto *target = qobject_cast<QQuickWebEngineProfile *>(object);
    if (!target || !target->isOffTheRecord()) return false;
    privateProfile_ = target;
    // The public and private pages share filtering, but never storage or cookies.
    browser_->attachQuickPrivateProfile(target);
    configureProfile(target);
    return true;
}

QString ViperBrowserController::newTabUrl() const
{
    const QString homePage = browser_->getSettings()->getValue(BrowserSetting::HomePage).toString().trimmed();
    switch (browser_->getSettings()->getValue(BrowserSetting::NewTabPage).toInt()) {
    // 上游 NewTabPage 的 0 与 2 语义完全一致：Viper 自带的新标签卡片依赖
    // 已被移除的 WebChannel 集成，两者都退回配置的搜索首页。
    // 原来的 case 2 与 case 0 实现一模一样，合并成一个标签，别再假装有两条路径。
    case 0:
    case 2:
        // P1-8b：homePage 为空时不能返回空串 —— QML 会拿它当地址去 load，空地址
        // 会让页面停在错误页。兜底 about:blank。
        return homePage.isEmpty() ? QStringLiteral("about:blank") : homePage;
    default:
        return QStringLiteral("about:blank");
    }
}

QString ViperBrowserController::resolveAddress(const QString &text) const
{
    const QString input = text.trimmed();
    if (input.isEmpty()) return {};

    // P1-5：带显式 scheme 的输入必须先过白名单。
    // 原来只要含 "://" 就交给 QUrl::fromUserInput 原样返回，于是
    // file:///etc/passwd、javascript:alert(1)、data:text/html,... 都能被
    // WebEngineView 直接加载 —— 前者等于把本机任意文件读给页面。
    if (looksLikeScheme(input)) {
        const QString scheme = input.left(input.indexOf(QLatin1Char(':'))).toLower();
        if (scheme == QLatin1String("about"))
            return input;                     // about:blank 一类空白页，无害
        if (scheme == QLatin1String("view-source")) {
            // view-source:file:///etc/passwd 同样能把本地文件内容读出来，
            // 只允许它包裹 http(s)。
            const QString inner = input.mid(input.indexOf(QLatin1Char(':')) + 1).trimmed().toLower();
            if (!inner.startsWith(QLatin1String("http://")) && !inner.startsWith(QLatin1String("https://")))
                return {};
            return input;
        }
        if (scheme != QLatin1String("http") && scheme != QLatin1String("https"))
            return {};                        // file:/javascript:/data:/chrome:/ftp: 一律拒绝
        // http/https：已经写明协议，交给 Qt 规范化即可。
        const QUrl explicitUrl = QUrl::fromUserInput(input);
        return explicitUrl.isValid() ? explicitUrl.toString() : QString{};
    }

    const bool hostLike = !input.contains(QLatin1Char(' '))
        && (input.contains(QLatin1Char('.'))
            || input.startsWith(QLatin1String("localhost"), Qt::CaseInsensitive));
    if (hostLike) {
        // P1-6：裸域名优先补 https。QUrl::fromUserInput() 默认补的是 http://，
        // 于是打开 example.com 会先走一段明文（现代站点多半直接拒绝或跳转）。
        const QUrl httpsUrl(QStringLiteral("https://") + input);
        if (httpsUrl.isValid() && !httpsUrl.host().isEmpty())
            return httpsUrl.toString();
        // 极少数解析不出来的（例如 "1.2.3"），退回 fromUserInput 再试一次；
        // 仍然失败就往下走搜索分支，不返回垃圾地址。
        const QUrl fallback = QUrl::fromUserInput(input);
        if (fallback.isValid() && !fallback.host().isEmpty())
            return fallback.toString();
    }

    // P1-7：文字搜索。上游 SearchEngineManager::getSearchRequest() 对 POST 型引擎
    // （SearchEngine.PostUrl 非空）返回的是 POST 端点 URL，查询词在 PostData 里，
    // 直接取 getUrl() 会丢掉查询词（用户看到的是搜索首页而不是结果页）。
    auto &manager = SearchEngineManager::instance();
    const HttpRequest request = manager.getSearchRequest(input);
    QUrl searchUrl = request.getUrl();
    if (request.getMethod() == HttpRequestMethod::POST || searchUrl.isEmpty() || !searchUrl.hasQuery()) {
        const SearchEngine engine = manager.getSearchEngineInfo(manager.getDefaultSearchEngine());
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(input));
        bool rebuilt = false;
        // 优先用引擎自带的 GET 模板（上游只替换 "=%s"，见 SearchEngineManager.cpp）。
        if (engine.QueryString.contains(QLatin1String("=%s"))) {
            QString getForm = engine.QueryString;
            getForm.replace(QLatin1String("=%s"), QLatin1String("=") + encoded);
            const QUrl candidate(getForm, QUrl::StrictMode);
            if (candidate.isValid() && !candidate.host().isEmpty()) {
                searchUrl = candidate;
                rebuilt = true;
            }
        }
        if (!rebuilt && !searchUrl.isEmpty()) {
            // 连 GET 模板都没有（纯 POST 引擎）：至少把查询词拼成 GET 参数，
            // 不返回一个一定丢词的端点地址。
            QUrlQuery query(searchUrl);
            query.addQueryItem(QStringLiteral("q"), input);
            searchUrl.setQuery(query);
        }
    }
    return searchUrl.toString();
}

QVariantMap ViperBrowserController::savedSession() const
{
    // P1-8c：这里保持 Q_INVOKABLE（不改成同名 Q_PROPERTY）。
    // QML 侧（Main.qml 的 Component.onCompleted）已经改成 `viperBrowser.savedSession()`
    // 的函数调用形式；如果 C++ 再暴露一个同名属性，QML 会把 `savedSession` 解析成
    // 属性值（QVariantMap），随后对 map 做函数调用 → TypeError，会话恢复反而彻底坏掉。
    //
    // P3-14：会话文件从 Chromium 的 profile 目录迁到了 AppConfigLocation（见
    // sessionFilePath()）。老用户上次留下的文件还在旧位置，这里兼容读取一次，
    // 下一次 saveSession() 自然写到新位置。
    QString path = sessionFilePath();
    if (!QFileInfo::exists(path)) {
        const QString legacyPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                                   + QStringLiteral("/viper-browser/quick-session.json");
        if (QFileInfo::exists(legacyPath))
            path = legacyPath;
    }
    const QFileInfo info(path);
    if (!info.isFile() || info.size() <= 0)
        return {};
    if (info.size() > maxSessionFileSize) {
        qWarning("quick-session: 文件过大(%lld 字节 > %lld)，按空会话处理",
                 static_cast<long long>(info.size()), static_cast<long long>(maxSessionFileSize));
        return {};
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(file.read(maxSessionFileSize), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        // 坏 JSON 不抛异常、不崩溃，也不要让下一次保存因为读不出来而卡住。
        qWarning("quick-session: 解析失败(%s)，按空会话处理", qPrintable(error.errorString()));
        return {};
    }
    return document.object().toVariantMap();
}

bool ViperBrowserController::saveSession(const QVariantList &tabs, int currentIndex)
{
    QVariantList publicTabs;
    int publicIndex = 0;
    for (int i = 0; i < tabs.size(); ++i) {
        const auto tab = tabs.at(i).toMap();
        if (tab.value("privateMode").toBool())
            continue;                          // 无痕标签不进会话文件
        // P1-8a：currentIndex 是**原始**标签数组里的下标。原实现拿
        // publicTabs.size() 跟它比较，前面只要有一个无痕标签就整个错位，
        // 恢复出来的「当前标签」指到别的页面上。
        if (i == currentIndex)
            publicIndex = publicTabs.size();
        publicTabs.append(tab);
    }
    // currentIndex 落在无痕标签上（或越界）时，退回首标签，避免恢复出一个空下标。
    if (publicIndex >= publicTabs.size())
        publicIndex = 0;

    const QString path = sessionFilePath();
    ensurePrivateDir(QFileInfo(path).absolutePath());

    QSaveFile file(path);
    const auto bytes = QJsonDocument::fromVariant(QVariantMap{{"tabs", publicTabs}, {"currentIndex", publicIndex}}).toJson();
    const bool ok = file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
    if (ok)
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    else
        qWarning("quick-session: 写入失败 %s", qPrintable(path));
    return ok;
}

QVariantList ViperBrowserController::searchEngines() const
{
    QVariantList result;
    const auto &manager = SearchEngineManager::instance();
    for (const auto &name : manager.getSearchEngineNames())
        result.append(QVariantMap{{"name", name}, {"query", manager.getQueryString(name)},
                                  {"default", name == manager.getDefaultSearchEngine()}});
    return result;
}

bool ViperBrowserController::addSearchEngine(const QString &name, const QString &queryTemplate)
{
    const QString cleanName = name.trimmed();
    const QString cleanQuery = queryTemplate.trimmed();
    if (cleanName.isEmpty() || cleanName.size() > 48 || cleanQuery.size() > 2048 ||
        cleanQuery.contains('\n') || cleanQuery.contains('\r')) return false;
    // P2-13：上游只替换 "=%s"（SearchEngineManager.cpp 里是
    // replace(QLatin1String("=%s"), ...)），只校验 "%s" 会放过一个永远不会被
    // 替换的模板 —— 用户点搜索时拿到的是带字面 %s 的地址，属于静默退化。
    if (cleanQuery.count(QStringLiteral("=%s")) != 1) return false;
    QString testQuery = cleanQuery;
    testQuery.replace(QStringLiteral("=%s"), QStringLiteral("=test"));
    const QUrl url(testQuery);
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https")) return false;

    auto &manager = SearchEngineManager::instance();
    const bool existed = manager.getSearchEngineNames().contains(cleanName);
    manager.addSearchEngine(cleanName, cleanQuery);
    // 上游 addSearchEngine() 只在「新建」分支 emit engineAdded（构造函数已转发到
    // searchEnginesChanged）；「更新同名引擎」分支是静默 return。
    // 所以只在这个不会发信号的分支补一次，避免新建时同一路径双发。
    if (existed)
        emit searchEnginesChanged();
    return true;
}

void ViperBrowserController::removeSearchEngine(const QString &name)
{
    // 上游在真正删除时会 emit engineRemoved（构造函数已转发到
    // searchEnginesChanged）；名字不存在时什么都没发生，也不需要通知 UI。
    SearchEngineManager::instance().removeSearchEngine(name);
}

void ViperBrowserController::setDefaultSearchEngine(const QString &name)
{
    // 同上：上游变化时会 emit defaultEngineChanged。
    SearchEngineManager::instance().setDefaultSearchEngine(name);
}

bool ViperBrowserController::javascriptEnabled() const
{
    return browser_->getSettings()->getValue(BrowserSetting::EnableJavascript).toBool();
}

bool ViperBrowserController::javascriptPopupsEnabled() const
{
    return browser_->getSettings()->getValue(BrowserSetting::EnableJavascriptPopups).toBool();
}

void ViperBrowserController::setJavascriptPopupsEnabled(bool enabled)
{
    browser_->getSettings()->setValue(BrowserSetting::EnableJavascriptPopups,enabled);
}

bool ViperBrowserController::imagesEnabled() const
{
    return browser_->getSettings()->getValue(BrowserSetting::AutoLoadImages).toBool();
}

void ViperBrowserController::recordVisit(const QUrl &url, const QString &title, bool privateMode)
{
    // P0-3：无痕标签的 URL 不能进持久历史。
    // QML 侧仍按 recordVisit(url, title) 调用，这里靠默认参数保持兼容。
    if (privateMode)
        return;
    // P0-2 隔离钩子：访客会话的访问记录不写进主用户的历史库。
    if (guestSession_)
        return;
    if (!url.isValid() || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https")))
        return;
    auto *history = qobject_cast<HistoryManager *>(browser_->getService(QStringLiteral("HistoryManager")));
    if (history)
        history->addVisit(url, title, QDateTime::currentDateTime(), url, false);
}

QVariantList ViperBrowserController::recentHistory() const
{
    QVariantList items;
    // P0-2 隔离钩子：访客读不到主用户的近期历史。
    if (guestSession_)
        return items;
    auto *history=qobject_cast<HistoryManager *>(browser_->getService(QStringLiteral("HistoryManager")));
    if(!history)return items;
    // P2-9：上游 HistoryStore 的查询就是 `LIMIT 15`，HistoryManager 也把
    // m_recentItems 裁到 15 条（HistoryManager.cpp:129）。这里再写 100 只是
    // 假装有 100 条 —— 直接透传上游结果，条数上限由上游定义。
    const auto &recent=history->getRecentItems();
    for(auto it=recent.begin();it!=recent.end();++it)
        items.append(QVariantMap{{QStringLiteral("title"),it->Title},
                                 {QStringLiteral("url"),it->URL.toString()},
                                 {QStringLiteral("lastVisit"),it->LastVisit}});
    return items;
}

void ViperBrowserController::clearHistory()
{
    // P0-2 隔离钩子：访客不能清掉主用户的历史。
    if (guestSession_)
        return;
    if(auto *history=qobject_cast<HistoryManager *>(browser_->getService(QStringLiteral("HistoryManager"))))
        history->clearAllHistory();
    // 这一次手动 emit 是必要的：上游 HistoryManager::clearAllHistory() 只清内存
    // 并投递数据库任务，**不** emit historyCleared（见 HistoryManager.cpp:58-64）。
    emit historyChanged();
}

void ViperBrowserController::requestAdBlockData(const QUrl &url, int token)
{
    auto *manager = qobject_cast<adblock::AdBlockManager *>(browser_->getService(QStringLiteral("AdBlockManager")));
    if (!manager) {
        emit adBlockDataReady(token, {}, {});
        return;
    }
    emit adBlockDataReady(token, manager->getStylesheet(URL(url)), manager->getDomainJavaScript(URL(url)));
}

bool ViperBrowserController::requestFilteringReady() const
{
    // 它反映的是「过滤管线是否装配完成」（RequestInterceptor 与 AdBlockManager
    // 都已创建），上游 BrowserApplication::requestFilteringReady() 就是
    // `m_requestInterceptor && m_adBlockManager`，构造完成后必然为真。
    // 想区分「规则是否已下载」需要 AdBlockManager 暴露 getNumSubscriptions()，
    // 但它在上游是 protected，本类拿不到 —— 那需要上游改动，这里不伪造。
    return browser_->requestFilteringReady();
}

bool ViperBrowserController::customSchemesReady() const
{
    return browser_->viperSchemeHandler() && browser_->blockedSchemeHandler();
}

bool ViperBrowserController::isBookmarked(const QUrl &url) const
{
    // P0-2 隔离钩子：访客态下主用户的书签对它不可见。
    if (guestSession_)
        return false;
    return bookmarks_ && bookmarks_->isBookmarked(url);
}

bool ViperBrowserController::addBookmark(const QUrl &url, const QString &title)
{
    if (!bookmarks_ || !url.isValid() || url.isEmpty())
        return false;
    // P2-13：书签会原样出现在浏览器地址栏，只允许 http/https；
    // 否则一条 file:///etc/passwd 书签就是一个稳定可复用的本地文件读取入口。
    if (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))
        return false;
    // P0-2 隔离钩子：访客不能改主用户的书签。
    if (guestSession_)
        return false;
    if (isBookmarked(url))
        return false;
    bookmarks_->appendBookmark(title.isEmpty() ? url.host() : title, url);
    // 这里不手动 emit bookmarksChanged：BookmarkManager::appendBookmark() 会
    // scheduleResetList()，resetBookmarkList() 结束时 emit bookmarksChanged，
    // 构造函数已把它接到本类信号。原来「手动 + 上游」各发一次 = 重复刷新。
    return true;
}

bool ViperBrowserController::removeBookmark(const QUrl &url)
{
    if (!bookmarks_ || !isBookmarked(url))
        return false;
    if (guestSession_)
        return false;
    bookmarks_->removeBookmark(url);
    // 同上：上游 resetBookmarkList() 负责 emit bookmarksChanged。
    return true;
}
