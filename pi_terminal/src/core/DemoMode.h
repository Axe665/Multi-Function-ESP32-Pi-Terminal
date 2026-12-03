#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

namespace security {
class AuditLog;
}

// 方案 §8.5：演示环境数据由 mock 生成，不混入真实用户；
// 初始化时为 5 个演示用户写"数据分析"同意记录（时间戳、操作者、构建号），
// UI 显示"演示模式"横幅。关闭隐私开关后只做本地建议。
class DemoMode : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(int consentUsers READ consentUsers NOTIFY activeChanged)

public:
    explicit DemoMode(QObject *parent = nullptr);

    bool active() const { return active_; }
    int consentUsers() const { return consentUsers_; }
    void setActive(bool active);

    // 写/补齐 5 个演示用户的同意记录；已存在且构建号一致时不重复写。
    bool ensureConsentRecords(QString *error = nullptr);
    QJsonObject consentRecord() const;

    // 方案 §8.3「审计」：同意记录必须同时进端 audit 表。宿主在用户库打开后
    // 把当前用户的审计入口注入进来（DemoMode 拿不到用户库/库密钥）。
    // 未注入时退回「consent.json + 运行日志」—— 文件里有完整的时间戳、
    // 操作者、构建号，但没有加密库里的证据链，所以在日志里明确标注 fallback。
    //
    // 生命周期：**不接管所有权**。用户库关闭/切用户前调用方必须先
    // setAuditLog(nullptr)，否则这里的裸指针会悬空。
    void setAuditLog(security::AuditLog *log) { auditLog_ = log; }

    // consent.json 的绝对路径（运维/测试用；未初始化也返回预期位置）。
    static QString consentPath();

signals:
    void activeChanged();

private:
    bool writeAuditConsent(int userCount);

    security::AuditLog *auditLog_ = nullptr;
    bool active_ = false;
    int consentUsers_ = 0;
};
