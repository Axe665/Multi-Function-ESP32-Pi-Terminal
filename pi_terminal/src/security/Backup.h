#pragma once

#include "security/UserDatabase.h"

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QVector>

namespace security {

class UserDatabase;

// 备份与恢复（报告 §7.1 / §7.2）。
//
// 两种备份：
//   - 个人备份：用户自己的密码加密**本人**数据。管理员也解不开。
//   - 整机备份：管理员备份账户/设备结构，用户资料仍是各自密文。
//
// P0 只实现个人备份（满足"用户能自己救回数据"这一条）；
// 整机备份需要跨用户遍历，涉及管理员不得解密成员数据，列 P1。
//
// 关键约束：
//   - 一致性快照：备份时冻结外部写入，再按块读同一时点
//   - 失败不覆盖：写到临时文件，校验通过才替换
//   - 不把明文写进临时目录：全程在内存里加密后一次落盘
namespace Backup {

// 用 const char[] 而不是 const char*，否则 sizeof 得到的是指针大小。
constexpr char kFileMagic[] = "OPTBK001";
constexpr int kMagicLen = 8;
constexpr int kSaltBytes = 16;
constexpr int kNonceBytes = 12;
constexpr int kTagBytes = 16;
constexpr int kMinPassword = 8;

// v1：只有 365 天聚合 history。
// v2：增加 module_records，history 仍是 365 天聚合。
// v3：history 改为全部原始分钟桶，恢复时是完整快照。
// v4：增加建议历史与绑定设备。
// v5：增加用户目录下的明文数据文件（便签、画图草稿），恢复时写回原路径。
constexpr int kFormatVersion = 5;

enum class Result {
    Ok,
    BadPassword,
    CorruptFile,          // 魔数/版本/长度/schema 不对
    WrongUser,            // 备份属于另一个用户
    UnsupportedVersion,   // 备份来自更新版本，当前程序打不开
    StorageUnavailable,
    InvalidArgument,
};

QString describe(Result result);
// 备份文件里记录 schema 标识；后台任务拼 JSON 时要用同一个。
QString schemaFor(int version);
// 稳定错误码：QML 用它做本地化，不依赖 describe() 的英文。
QString code(Result result);

// 只读文件头，不解密。成功返回 1..N；读不到/魔数不对返回 0。
int peekVersion(const QString &path);

struct Snapshot {
    int version = 0;
    QString userId;
    QVector<UserDatabase::HistoryBucket> history;
    QVector<UserDatabase::ModuleRecord> records;
    QVector<UserDatabase::AdviceRow> advice;              // v4
    QVector<UserDatabase::BoundDevice> boundDevices;      // v4
    // v5：用户目录 files/ 下的数据文件（文件名 → 文本内容），恢复时由调用方写回。
    QMap<QString, QString> files;
};

// 备份当前打开的用户库到 path。password 由用户提供，不落盘。
// files 是用户目录下要一并备份的文本文件（便签、画图草稿），v5 起写入备份。
Result create(const UserDatabase &database, const QString &path, const QString &password,
              const QMap<QString, QString> &files = {});

// 从 path 恢复进当前打开的用户库。
// 恢复前会校验备份里的 userId 与当前会话一致，防止串档。
// filesOut 非空时，把备份里的 v5 文件段交给调用方写回用户目录。
Result restore(UserDatabase *database, const QString &path, const QString &password,
               const QString &expectedUserId, QMap<QString, QString> *filesOut = nullptr);

// ---- 后台任务使用的低层原语 ----
// seal/open 不碰数据库，可以放到 worker 线程。
Result seal(const QJsonObject &body, const QString &path, const QString &password);
Result open(const QString &path, const QString &password, int *version, QJsonObject *body);

// 校验已解密的 JSON；不碰数据库。version 来自文件头。
Result parse(const QJsonObject &body, int version, Snapshot *snapshot);

// 对已校验的 Snapshot 执行 v1/v2/v3 恢复矩阵；调用方负责事务。
Result apply(UserDatabase *database, const Snapshot &snapshot);

// JSON 行转换：后台任务分块导出和同步 create 共用。
QJsonObject historyToJson(const UserDatabase::HistoryBucket &bucket);
QJsonObject recordToJson(const UserDatabase::ModuleRecord &record);
QJsonObject adviceToJson(const UserDatabase::AdviceRow &row);
QJsonObject boundDeviceToJson(const UserDatabase::BoundDevice &device);

}  // namespace Backup

}  // namespace security
