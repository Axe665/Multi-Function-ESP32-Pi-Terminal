#pragma once

#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include "core/DataSchema.h"

namespace security {
class UserDatabase;
}
class ConnectionManager;

// ---- 纯函数（暴露给单元测试 tests/module_summary_test.cpp）----
// 按一条 summary 声明把最新记录的 payload 拼成一行胶囊文案；
// 任一字段缺失返回空串（这个胶囊不显示）。format 占位符为 {字段名}。
QString moduleSummaryBadgeText(const DataSchema::Record &declaration,
                               const DataSchema::Summary &summary,
                               const QJsonObject &payload);
// 采集时间的绝对展示：当天 HH:mm / 昨天 HH:mm / MM-dd HH:mm。
QString moduleSummaryTimeText(qint64 tsMs, qint64 nowMs);

// 助手「已连接模块」行里的小胶囊数据源。
//
// 设计（2026-12）：模块不写 JS，也不参与界面渲染。manifest 的
// data_schema.records.<名>.summary 声明「显示哪些字段、怎么拼」，宿主按
// (moduleId, instance, record) 从 module_records 取最新一条记录渲染：
//
//   { instance, title, moduleId, connected, stale, timeText,
//     badges: [ {text, stale} ] }
//
// 数据来自落库的记录而不是模块页上报，所以模块页没打开也有数据
// （血压假模块的推送 Timer 就写在它自己的 QML 里）。
//
// 断连模块的行保留 24 小时（见 Grilling Q7）：设备拔掉的那一刻正是用户
// 最需要看到「暂无数据」的时刻，行不能跟着消失。
class ModuleSummaryModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList summaries READ summaries NOTIFY summariesChanged)

public:
    explicit ModuleSummaryModel(QObject *parent = nullptr);

    // 由 TerminalApplication 在登录 / 切用户时更新；nullptr = 未登录。
    void setDatabase(security::UserDatabase *database);
    void setConnectionManager(ConnectionManager *manager);
    // 仅诊断/截图路径使用（--preview-summary）：本机没有真实模块可 attach 时，
    // 额外注入几张「已连接」卡片，让 refresh() 照常从库里取记录、按 manifest
    // 声明渲染。生产路径永远为空，不影响真实卡片。
    void setPreviewCards(const QVariantList &cards);
    // 同上：预览卡片不在 ConnectionManager 的 profiles 里，dataSchema() 查不到，
    // 这里单独给它们注入 manifest 解析出的 schema。
    void setPreviewSchema(const QString &instance, const DataSchema &schema);

    QVariantList summaries() const { return summaries_; }

    // 重算所有模块的胶囊。卡片变化、登录切换、面板打开与可见态轮询都走它。
    Q_INVOKABLE void refresh();

    // 进程退出前调用：QML 引擎析构时面板的定时器/绑定仍可能触发一次 refresh()，
    // 那一刻会话与连接管理器可能已经拆了一半，直接读就是 Use-After-Free
    // （实测 --ui-audit 退出阶段 SIGSEGV 在 refresh()）。
    void shutdown();

signals:
    void summariesChanged();

private:
    struct KnownModule {
        int moduleId = 0;
        QString title;
        qint64 lastSeenMs = 0;
    };

    void loadKnown();
    void persistKnown();

    security::UserDatabase *database_ = nullptr;
    // QPointer：连接管理器是 QObject，析构时会自动置空。
    QPointer<ConnectionManager> manager_;
    bool active_ = true;
    QHash<QString, KnownModule> known_;
    QVariantList previewCards_;
    QHash<QString, DataSchema> previewSchemas_;
    QVariantList summaries_;
};
