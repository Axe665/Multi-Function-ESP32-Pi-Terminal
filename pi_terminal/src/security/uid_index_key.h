#pragma once

#include <QByteArray>

// UID 索引密钥的**唯一**入口。契约由 `F-REVIEW-2.md` §5.3.2 DR-14 冻结，
// 签名**不带 namespace**（原样：`bool uidIndexKey(QByteArray *out32);`）。
//
// 归属：**Z 实现**（T-04 / T-10 可信存储域）。匿名化修订后宿主不再用它派生
// 刷卡索引：`ConnectionManager` 在 PBR1 认证完成后把本密钥经加密控制通道下发给
// 桥板（`core/RfidKey.cpp`），由桥板计算 `uid_index`。宿主只读密钥用于下发。
//
//   - 成功：写出 32 字节到 `out32` 并返回 true。
//   - 密钥不可用（未生成 / 损坏 / 权限不足）：返回 false，并且**不得**
//     写出部分数据、不得返回全零密钥。
//   - 位置：整机单钥，`AppConfigLocation/uid_index.key`，0600。
//     理由（§0.6）：刷卡的用途是选用户，发生在登录之前，不能放每用户 DB。
bool uidIndexKey(QByteArray *out32);

// 只读探测：文件存在且长度精确（32 字节）时返回 true，**不把密钥读进内存**。
// 用途：给 SecurityStatus 一类「只需知道密钥是否可用」的调用方判定 ready，
// 避免为了检查存在而短暂持有一份密钥。配合 uidIndexKey() 可区分两种故障：
//   present()==false            → 文件缺失（首次绑卡前会在启动时生成）；
//   present()==true 且 key() 失败 → 文件损坏/权限不足，须按损坏处理，不得回退明文。
bool uidIndexKeyPresent();

// 首次绑卡前调用：缺失时生成 32 字节并落盘（GENERATE 即以 0600 创建，无 umask 窗口）。
// 已存在则原样保留。
bool ensureUidIndexKey();

// 轮换会让所有旧 UID 索引失效，须重新绑卡；不静默迁移。
// 失败时不破坏现有密钥。
bool rotateUidIndexKey();
