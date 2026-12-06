#pragma once

#include <QObject>
#include <QPointer>
#include <QVariantList>
#include <QVariantMap>
#include <QNetworkCookie>
#include <QtWebEngineQuick/qquickwebengineprofile.h>
#include <QWebEngineUrlSchemeHandler>

class BookmarkManager;
class BrowserApplication;
class NetworkGate;
class ViperBrowserController final : public QObject {
    Q_OBJECT
    // 浏览器的 WebEngineProfile 是否已挂上（attachProfile 成功后为 true）。
    // 之前只有 getter + 信号没有 Q_PROPERTY，QML 读不到，浏览器页无法据此显示加载态。
    Q_PROPERTY(bool profileReady READ profileReady NOTIFY profileReadyChanged)
    Q_PROPERTY(QVariantMap preferences READ preferences NOTIFY browserSettingsChanged)
    Q_PROPERTY(QVariantList cookies READ cookies NOTIFY cookiesChanged)
    Q_PROPERTY(QVariantList subscriptions READ subscriptions NOTIFY subscriptionsChanged)
    Q_PROPERTY(QVariantList searchEngines READ searchEngines NOTIFY searchEnginesChanged)

public:
    explicit ViperBrowserController(QObject *parent = nullptr);
    ~ViperBrowserController() override;
    // 联网门控：宿主注入后，浏览器里**所有**请求都受总开关与「浏览器联网」约束。
    void setNetworkGate(NetworkGate *gate);

    // 访客隔离：访客**不落盘**，一律走 off-the-record profile
    // （QML 侧 `profile: privateMode ? terminalPrivateProfile : terminalViperProfile`，
    // 访客态下所有标签的 privateMode 都是 true）。所以这里不再切
    // persistentStoragePath —— 切了也没用：Qt 要求页面创建前设置，运行中会被
    // 静默忽略，而访客根本不需要一份持久目录。
    // 登录/退出时由 QML 监听 guestModeChanged 清空标签，避免看到上一个用户的页面。
    Q_INVOKABLE void setGuestProfile(bool guest, const QString &guestId);

    // 当前会话是否处于访客态。QML 用它决定新标签的 privateMode。
    Q_PROPERTY(bool guestMode READ guestMode NOTIFY guestModeChanged)
    bool guestMode() const { return guestActive_; }

    // 会话用户（非访客）变化时调用。每个用户的历史与书签各自一个库文件：
    //   <AppData>/viper-browser/users/<id>/{history.db,bookmarks.db}
    // 传空串表示未登录：不切库（未登录时也不该往任何人的库里写）。
    // 访客不调用（访客走无痕 profile，根本不产生持久记录）。
    Q_INVOKABLE void setSessionUser(const QString &userId);

    Q_INVOKABLE QVariantList bookmarks() const;
    Q_INVOKABLE QString downloadDirectory() const;
    Q_INVOKABLE QString profileStoragePath() const;
    Q_INVOKABLE QString profileCachePath() const;
    Q_INVOKABLE bool attachProfile(QObject *profile);
    Q_INVOKABLE bool javascriptEnabled() const;
    Q_INVOKABLE bool javascriptPopupsEnabled() const;
    Q_INVOKABLE void setJavascriptPopupsEnabled(bool enabled);
    Q_INVOKABLE bool imagesEnabled() const;
    // P0-3：privateMode 为默认参数，QML 侧仍只传 2 个参数即可编译/调用，
    // 无痕标签的访问记录在进入持久历史前就被丢弃。
    Q_INVOKABLE void recordVisit(const QUrl &url, const QString &title, bool privateMode = false);
    Q_INVOKABLE QVariantList recentHistory() const;
    Q_INVOKABLE void clearHistory();
    Q_INVOKABLE void requestAdBlockData(const QUrl &url, int token);
    Q_INVOKABLE bool requestFilteringReady() const;
    Q_INVOKABLE bool customSchemesReady() const;
    Q_INVOKABLE bool addBookmark(const QUrl &url, const QString &title);
    Q_INVOKABLE bool removeBookmark(const QUrl &url);
    QVariantMap preferences() const;
    Q_INVOKABLE bool setPreference(const QString &key, const QVariant &value);
    QVariantList cookies() const;
    Q_INVOKABLE bool setCookie(const QString &rawCookie, const QUrl &origin);
    Q_INVOKABLE void deleteCookie(int index);
    Q_INVOKABLE void clearCookies();
    Q_INVOKABLE void clearCache();
    QVariantList subscriptions() const;
    // P2-12：订阅管理原来一律返回 void，失败的四种情形（adBlock 关闭、scheme 不支持、
    // 行号越界、上游拒绝）在 UI 上完全看不见。改成返回 bool 并由 lastErrorCode() 给出
    // 可判定的错误码。QML 侧忽略返回值也不会编译失败。
    Q_INVOKABLE bool installSubscription(const QUrl &url);
    Q_INVOKABLE bool updateSubscriptions();
    Q_INVOKABLE bool toggleSubscription(int row);
    Q_INVOKABLE bool removeSubscription(int row);
    // 最近一次订阅/设置操作失败的原因（空串表示没有失败过）。
    Q_INVOKABLE QString lastError() const { return lastError_; }
    Q_INVOKABLE QString lastErrorCode() const { return lastErrorCode_; }
    Q_INVOKABLE bool attachPrivateProfile(QObject *profile);
    Q_INVOKABLE QString newTabUrl() const;
    Q_INVOKABLE QString resolveAddress(const QString &text) const;
    Q_INVOKABLE QVariantMap savedSession() const;
    Q_INVOKABLE bool saveSession(const QVariantList &tabs, int currentIndex);
    QVariantList searchEngines() const;
    Q_INVOKABLE bool addSearchEngine(const QString &name, const QString &queryTemplate);
    Q_INVOKABLE void removeSearchEngine(const QString &name);
    Q_INVOKABLE void setDefaultSearchEngine(const QString &name);

signals:
    void profileReadyChanged();
    void guestModeChanged();
    void bookmarksChanged();
    void adBlockDataReady(int token, const QString &css, const QString &script);
    void historyChanged();
    void browserSettingsChanged();
    void cookiesChanged();
    void subscriptionsChanged();
    void searchEnginesChanged();
    void lastErrorChanged();

private:
    void appendBookmarks(QVariantList &items, const class BookmarkNode *node) const;
    // 以下两个原来是公开接口，QML/C++ 两侧都没有调用方（已 grep 确认），
    // 但内部逻辑（attachProfile/configureProfile）依赖它们，因此降级为私有而非删除。
    QQuickWebEngineProfile *profile() const;
    bool profileReady() const;
    bool isBookmarked(const QUrl &url) const;

    void configureProfile(QQuickWebEngineProfile *profile);
    // 显式建目录（0700）：查询类接口不再有 mkpath 副作用。
    void ensurePrivateDir(const QString &path) const;
    // 访客 web 存储（localStorage/IndexedDB）能清的那部分：只在路径确实是当前
    // profile 的存储目录时才动手，绝不误删主用户数据。
    void applyNetworkGate();
    void setLastError(const QString &code, const QString &message);
    void clearLastError();
    QString guestBasePath() const;
    QString sessionFilePath() const;

    BrowserApplication *browser_ = nullptr;
    BookmarkManager *bookmarks_ = nullptr;
    NetworkGate *gate_ = nullptr;
    QList<QNetworkCookie> cookies_;
    QPointer<QQuickWebEngineProfile> privateProfile_;
    QMetaObject::Connection cookieAddedConnection_;
    QMetaObject::Connection cookieRemovedConnection_;
    QMetaObject::Connection gateConnection_;

    // Qt 只在任何 page 创建之前接受 setPersistentStoragePath()/setCachePath()；
    // 浏览器跑起来之后再调会被静默忽略。attachProfile 时把它置位，
    // setGuestProfile 据此决定「切路径」还是「只清 cookie + 警告」。
    bool profileUsed_ = false;

    // P0-1：上一次的访客态。TerminalApplication 把 setGuestProfile 挂在
    // SessionManager::changed 上，而 lock()/unlock()/login()/logout() 都会 emit changed。
    // 只有这两个值真的变了才说明「会话身份切换了」，否则一个 cookie 都不能动。
    bool guestActive_ = false;
    QString guestId_;

    // P0-2：跨用户隔离钩子。上游 HistoryManager/BookmarkManager 没有用户维度
    // （数据库里没有 userId 列、也没有按用户切库的接口），这里只能做到
    // 「访客态下不读、不写主用户的收藏与历史」。
    bool guestSession_ = false;
    QString sessionUserId_;

    // 历史/书签库当前指向哪个用户（空 = 还没切过，仍用应用默认的一份）。
    QString storageUserId_;

    QString lastError_;
    QString lastErrorCode_;
};
