#include "core/ModuleSummaryModel.h"

#include "core/ConnectionManager.h"
#include "core/DataSchema.h"
#include "i18n/Translations.h"
#include "security/UserDatabase.h"

#include <QDateTime>
#include <QJsonObject>
#include <QJsonValue>
#include <QSettings>
#include <QVariantMap>

#include <algorithm>
#include <cmath>

namespace {

constexpr qint64 kKeepDisconnectedMs = 24LL * 3600 * 1000;
// 设置键：断连模块要跨重启保留 24 小时，只放在内存里重启就没用了。
const char *const kKnownKey = "moduleSummary/known";

QString formatNumber(double value)
{
    if (!std::isfinite(value)) return QString();
    if (std::abs(value - std::round(value)) < 1e-9 && std::abs(value) < 1e15)
        return QString::number(static_cast<qint64>(std::llround(value)));
    return QString::number(value, 'f', 1);
}

// 记录里的值 → 界面文案。bool 在健康/设备类字段里几乎都是「开/关」，
// 直接交给用户读；数字整数不带小数点，小数保留一位（体温 36.5 这种）。
QString formatFieldValue(const DataSchema::Field &field, const QJsonValue &value)
{
    if (value.isUndefined() || value.isNull()) return QString();
    if (value.isBool()) {
        const bool on = value.toBool();
        if (field.type == QLatin1String("bool"))
            return on ? i18n::t(QStringLiteral("开")) : i18n::t(QStringLiteral("关"));
        return on ? i18n::t(QStringLiteral("是")) : i18n::t(QStringLiteral("否"));
    }
    if (value.isString()) return value.toString();
    if (value.isDouble()) return formatNumber(value.toDouble());
    return QString();
}

// 胶囊文案。有 format 就按模板；没有就按字段顺序拼「值 单位 · 值 单位」，
// 单位来自 schema 的 fields.<名>.unit（Grilling Q9）。
// 任一字段缺失时返回空串：宁可这个胶囊不显示，也不显示「128/ mmHg」。
}  // namespace

QString moduleSummaryBadgeText(const DataSchema::Record &declaration,
                               const DataSchema::Summary &summary,
                               const QJsonObject &payload)
{
    if (!summary.format.isEmpty()) {
        QString out = summary.format;
        for (const QString &name : summary.fields) {
            const QString text = formatFieldValue(declaration.fields.value(name),
                                                  payload.value(name));
            if (text.isEmpty()) return QString();
            out.replace(QStringLiteral("{%1}").arg(name), text);
        }
        return out;
    }
    QStringList parts;
    for (const QString &name : summary.fields) {
        const DataSchema::Field field = declaration.fields.value(name);
        const QString text = formatFieldValue(field, payload.value(name));
        if (text.isEmpty()) continue;
        parts.append(field.unit.isEmpty() ? text : text + QLatin1Char(' ') + field.unit);
    }
    return parts.join(QStringLiteral(" · "));
}

// 绝对时间（Grilling Q11）：当天 HH:mm，昨天「昨天 HH:mm」，更早「MM-dd HH:mm」。
// 相对时间每次轮询都在变，20 秒一刷会一直重绘，而且对照日志时容易算错。
QString moduleSummaryTimeText(qint64 tsMs, qint64 nowMs)
{
    if (tsMs <= 0) return QString();
    const QDateTime stamp = QDateTime::fromMSecsSinceEpoch(tsMs);
    const QDate today = QDateTime::fromMSecsSinceEpoch(nowMs).date();
    if (stamp.date() == today)
        return stamp.toString(QStringLiteral("HH:mm"));
    if (stamp.date() == today.addDays(-1))
        return i18n::t(QStringLiteral("昨天")) + QLatin1Char(' ')
               + stamp.toString(QStringLiteral("HH:mm"));
    return stamp.toString(QStringLiteral("MM-dd HH:mm"));
}

namespace {

QString recordKey(int moduleId, const QString &instance, const QString &record)
{
    return QStringLiteral("%1|%2|%3").arg(moduleId).arg(instance, record);
}

}  // namespace

ModuleSummaryModel::ModuleSummaryModel(QObject *parent)
    : QObject(parent)
{
    loadKnown();
}

void ModuleSummaryModel::setDatabase(security::UserDatabase *database)
{
    if (database_ == database) return;
    database_ = database;
    // 切用户时胶囊必须跟着换库：旧用户的读数绝不允许留在界面上。
    refresh();
}

void ModuleSummaryModel::setConnectionManager(ConnectionManager *manager)
{
    if (manager_ == manager) return;
    manager_ = manager;
    if (manager_)
        connect(manager_, &ConnectionManager::cardsChanged,
                this, &ModuleSummaryModel::refresh);
    refresh();
}

void ModuleSummaryModel::setPreviewCards(const QVariantList &cards)
{
    previewCards_ = cards;
    refresh();
}

void ModuleSummaryModel::setPreviewSchema(const QString &instance, const DataSchema &schema)
{
    previewSchemas_.insert(instance, schema);
}

void ModuleSummaryModel::loadKnown()
{
    QSettings settings;
    const QVariantList stored = settings.value(QString::fromLatin1(kKnownKey)).toList();
    for (const QVariant &item : stored) {
        const QVariantMap map = item.toMap();
        const QString instance = map.value(QStringLiteral("instance")).toString();
        if (instance.isEmpty()) continue;
        KnownModule module;
        module.moduleId = map.value(QStringLiteral("moduleId")).toInt();
        module.title = map.value(QStringLiteral("title")).toString();
        module.lastSeenMs = map.value(QStringLiteral("lastSeenMs")).toLongLong();
        known_.insert(instance, module);
    }
}

void ModuleSummaryModel::persistKnown()
{
    QVariantList stored;
    for (auto it = known_.cbegin(); it != known_.cend(); ++it) {
        QVariantMap map;
        map.insert(QStringLiteral("instance"), it.key());
        map.insert(QStringLiteral("moduleId"), it.value().moduleId);
        map.insert(QStringLiteral("title"), it.value().title);
        map.insert(QStringLiteral("lastSeenMs"), it.value().lastSeenMs);
        stored.append(map);
    }
    QSettings settings;
    settings.setValue(QString::fromLatin1(kKnownKey), stored);
}

void ModuleSummaryModel::shutdown()
{
    active_ = false;
    manager_ = nullptr;
    database_ = nullptr;
}

void ModuleSummaryModel::refresh()
{
    if (!active_) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QVariantList result;

    // ---- 1. 当前已连接的模块（卡片 ready）----
    QHash<QString, QVariantMap> connectedCards;
    if (!previewCards_.isEmpty()) {
        for (const QVariant &value : previewCards_) {
            const QVariantMap card = value.toMap();
            const QString instance = card.value(QStringLiteral("instance")).toString();
            if (instance.isEmpty()) continue;
            connectedCards.insert(instance, card);
            KnownModule &known = known_[instance];
            known.moduleId = card.value(QStringLiteral("moduleId")).toInt();
            known.title = card.value(QStringLiteral("title")).toString();
            known.lastSeenMs = now;
        }
    }
    if (manager_) {
        const QVariantList cards = manager_->cards();
        for (const QVariant &value : cards) {
            const QVariantMap card = value.toMap();
            if (!card.value(QStringLiteral("ready")).toBool()) continue;
            const QString instance = card.value(QStringLiteral("instance")).toString();
            if (instance.isEmpty()) continue;
            connectedCards.insert(instance, card);
            KnownModule &known = known_[instance];
            known.moduleId = card.value(QStringLiteral("moduleId")).toInt();
            known.title = card.value(QStringLiteral("title")).toString();
            known.lastSeenMs = now;
        }
    }

    // ---- 2. 最新记录（按 moduleId+instance+record 分组）----
    QHash<QString, security::UserDatabase::ModuleRecord> latest;
    if (database_) {
        const auto rows = database_->latestModuleRecords();
        for (const auto &row : rows)
            latest.insert(recordKey(row.moduleId, row.instance, row.record), row);
    }

    // ---- 3. 组装：已连接的先出，再看 24 小时内断连的 ----
    auto appendEntry = [&](const QString &instance, const KnownModule &known, bool connected) {
        QVariantMap entry;
        entry.insert(QStringLiteral("instance"), instance);
        entry.insert(QStringLiteral("moduleId"), known.moduleId);
        entry.insert(QStringLiteral("title"), known.title);
        entry.insert(QStringLiteral("connected"), connected);

        QVariantList badges;
        bool anyStale = false;
        // declared：模块在 manifest 里声明过至少一个胶囊。
        // 没声明的老模块显示「已连接」（保持原有文案），
        // 声明了但还没落库的显示「暂无数据」——两者对用户的含义完全不同。
        bool declared = false;
        qint64 newestStamp = 0;
        if (connected) {
            const DataSchema schema = previewSchemas_.contains(instance)
                                      ? previewSchemas_.value(instance)
                                      : (manager_ ? manager_->dataSchema(instance) : DataSchema{});
            if (schema.isValid()) {
                // 记录名排序，保证「声明顺序」在多条 record 之间也是稳定的。
                for (const QString &recordName : schema.recordNames()) {
                    if (badges.size() >= 3) break;
                    const auto declaration = schema.record(recordName);
                    if (!declaration || declaration->summaries.isEmpty()) continue;
                    declared = true;
                    const auto rowIt = latest.constFind(recordKey(known.moduleId, instance,
                                                                  recordName));
                    if (rowIt == latest.constEnd()) continue;
                    const auto &row = rowIt.value();
                    const qint64 stamp = row.recordedAt > 0 ? row.recordedAt : row.receivedAt;
                    newestStamp = qMax(newestStamp, stamp);
                    for (const DataSchema::Summary &summary : declaration->summaries) {
                        if (badges.size() >= 3) break;
                        const QString text = moduleSummaryBadgeText(*declaration, summary, row.payload);
                        if (text.isEmpty()) continue;
                        const bool stale = stamp > 0
                                           && (now - stamp) > summary.staleAfterSec * 1000LL;
                        anyStale = anyStale || stale;
                        QVariantMap badge;
                        badge.insert(QStringLiteral("text"), text);
                        badge.insert(QStringLiteral("stale"), stale);
                        badges.append(badge);
                    }
                }
            }
        }

        entry.insert(QStringLiteral("badges"), badges);
        entry.insert(QStringLiteral("declared"), declared);
        entry.insert(QStringLiteral("stale"), anyStale);
        entry.insert(QStringLiteral("timeText"), moduleSummaryTimeText(newestStamp, now));
        result.append(entry);
    };

    for (auto it = connectedCards.cbegin(); it != connectedCards.cend(); ++it)
        appendEntry(it.key(), known_.value(it.key()), true);

    for (auto it = known_.cbegin(); it != known_.cend(); ++it) {
        if (connectedCards.contains(it.key())) continue;
        if (it.value().lastSeenMs <= 0) continue;
        if (now - it.value().lastSeenMs > kKeepDisconnectedMs) continue;
        appendEntry(it.key(), it.value(), false);
    }

    // QHash 遍历顺序不稳定：不排序的话每次刷新行的顺序都可能变。
    // 已连接的在前面，同组内按标题排。
    std::sort(result.begin(), result.end(), [](const QVariant &lhs, const QVariant &rhs) {
        const QVariantMap a = lhs.toMap();
        const QVariantMap b = rhs.toMap();
        const bool connectedA = a.value(QStringLiteral("connected")).toBool();
        const bool connectedB = b.value(QStringLiteral("connected")).toBool();
        if (connectedA != connectedB) return connectedA;
        return a.value(QStringLiteral("title")).toString()
               < b.value(QStringLiteral("title")).toString();
    });

    // 清掉超过 24 小时的已知模块，别让设置文件无限长。
    for (auto it = known_.begin(); it != known_.end();) {
        if (!connectedCards.contains(it.key()) && it.value().lastSeenMs > 0
            && now - it.value().lastSeenMs > kKeepDisconnectedMs) {
            it = known_.erase(it);
        } else {
            ++it;
        }
    }
    persistKnown();

    if (result == summaries_) return;
    summaries_ = result;
    emit summariesChanged();
}
