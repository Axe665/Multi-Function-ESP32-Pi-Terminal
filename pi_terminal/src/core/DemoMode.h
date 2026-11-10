#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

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

signals:
    void activeChanged();

private:
    static QString consentPath();
    bool active_ = false;
    int consentUsers_ = 0;
};
