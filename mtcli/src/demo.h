#pragma once

#include <QString>

namespace mtcli {

struct DemoOptions {
    QString pace = QStringLiteral("real");  // real=30 s/record, fast=1 s/record
    int users = 5;
    QString pin = QStringLiteral("213213");
    bool force = false;
};

// 前台跑假数据注入（systemd 用）。返回进程退出码。
int demoServe(const DemoOptions &options);
// 读 /run/mtcli-demo/state.json（或 XDG_RUNTIME_DIR 等价路径）。
int demoStatus();
// 打印 /run/mtcli-demo 路径下最近一次注入统计。

}  // namespace mtcli
