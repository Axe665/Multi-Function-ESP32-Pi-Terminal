// 报告 f-day1 §5：前台能力与任务能力分离。
//
// TaskCapability 是端侧唯一"任务态写入权"的载体：
//   - 锁屏只撤销**前台**能力，任务仍可向原用户的同一任务追加样本；
//   - 但读不到历史、不能切用户、不能导出；
//   - 切用户/退出前必须先收尾任务，迟到事件不得挂到新用户。
//
// 覆盖边界（重要，已与本文件断言一一对应）：
//   1. 本类**没有内部 wall-clock TTL**。"有效期"由持有方表达：
//      SessionManager::finishTask / cancelTaskAsIncomplete 撤销并推进代次
//      （src/security/SessionManager.cpp:1334-1345、1369-1377），
//      SessionManager::clear 在登录/解锁/切用户时撤销全部任务（同文件:1416-1421）。
//      因此"过期被拒"在这里以 revoke() + 代次推进断言，不去测一个不存在的 TTL 字段。
//   2. canAppend 只做**值比较**，不校验字段非空。空 deviceId 的令牌对空参数放行——
//     生产里构造不出来（SessionManager::startTask 显式拒绝空 activeUserId/deviceId，
//      同文件:1354），本文件把这条契约写死并标注为待收紧项，避免以后误改成"通配"。
#include "security/TaskCapability.h"

#include <QtTest>

using namespace security;

class TaskCapabilityTest final : public QObject
{
    Q_OBJECT

private slots:
    // 令牌在"有效期内"（未撤销、代次未推进、scope 完全一致）必须被接受，
    // 且任务令牌拿不到历史读取权。
    void taskTokenAcceptsMatchingAppend()
    {
        TaskCapability task(TaskCapability::Kind::Task, QStringLiteral("user-a"),
                            QStringLiteral("task-1"), QStringLiteral("planter-1"), 7);
        QCOMPARE(task.kind(), TaskCapability::Kind::Task);
        QCOMPARE(task.originUserId(), QStringLiteral("user-a"));
        QCOMPARE(task.taskId(), QStringLiteral("task-1"));
        QCOMPARE(task.deviceId(), QStringLiteral("planter-1"));
        QCOMPARE(task.generation(), qint64(7));
        QVERIFY(!task.revoked());
        QVERIFY(!task.incomplete());

        // 归属、设备、代次三者同时命中才允许追加（SessionManager::appendTaskSample）。
        QVERIFY(task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 7));
        // 任务令牌读不到历史：锁屏只撤前台，撤销读权是另一条路径。
        QVERIFY(!task.canReadHistory());
    }

    // 令牌绑定的用户/设备不匹配必须拒绝 —— 这条就是"迟到事件不能挂到新用户"
    // 与"同一模块换设备不能串档"的底层保证。
    void taskTokenRejectsForeignDeviceOrUser()
    {
        TaskCapability task(TaskCapability::Kind::Task, QStringLiteral("user-a"),
                            QStringLiteral("task-1"), QStringLiteral("planter-1"), 7);

        // 换设备：另一个同型号模块的 instance，不能共用任务。
        QVERIFY(!task.canAppend(QStringLiteral("planter-2"), QStringLiteral("user-a"), 7));
        // 换用户：切用户后旧任务令牌不得把数据写进新用户名下。
        QVERIFY(!task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-b"), 7));
        // 代次不符：同一 taskId 被重建后，旧代次的迟到回调。
        QVERIFY(!task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 8));
        // 空参数不是通配符：任何字段为空都必须落到不匹配。
        QVERIFY(!task.canAppend(QString(), QStringLiteral("user-a"), 7));
        QVERIFY(!task.canAppend(QStringLiteral("planter-1"), QString(), 7));
        QVERIFY(!task.canAppend(QString(), QString(), 7));
    }

    // 前台令牌不能冒充任务令牌追加数据：写入只能走 Kind::Task。
    void foregroundTokenCannotAppend()
    {
        TaskCapability foreground(TaskCapability::Kind::Foreground, QStringLiteral("user-a"),
                                  QStringLiteral("task-1"), QStringLiteral("planter-1"), 0);
        QVERIFY(!foreground.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 0));
        QVERIFY(foreground.canReadHistory());

        // 锁屏/登出撤销前台能力后连历史也读不到。
        foreground.revoke();
        QVERIFY(foreground.revoked());
        QVERIFY(!foreground.canReadHistory());
        QVERIFY(!foreground.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 0));
    }

    // 撤销即"过期"：撤销后所有入口失败，且不可逆（没有 unrevoke）。
    // §5.3：显式取消的任务标记为 incomplete，但标记本身不阻断收尾前的追加。
    void revokedTokenIsRejectedAndIrreversible()
    {
        TaskCapability task(TaskCapability::Kind::Task, QStringLiteral("user-a"),
                            QStringLiteral("task-1"), QStringLiteral("planter-1"), 3);
        QVERIFY(task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 3));

        task.revoke();
        QVERIFY(task.revoked());
        QVERIFY2(!task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 3),
                 "revoked task capability must not accept appends");
        QVERIFY(!task.canReadHistory());

        // 撤销是对象级：重建同一 scope 的新令牌才是唯一恢复路径
        // （SessionManager::startTask 用当前代次重建）。
        TaskCapability rebuilt(TaskCapability::Kind::Task, QStringLiteral("user-a"),
                               QStringLiteral("task-1"), QStringLiteral("planter-1"), 3);
        QVERIFY(!rebuilt.revoked());
        QVERIFY(rebuilt.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 3));

        // 取消（无法确认测量是否完成）：标记不完整，但仍允许把已采集的样本追加完，
        // 记录本身由上层标记为 invalid，而不是丢掉。
        TaskCapability cancelled(TaskCapability::Kind::Task, QStringLiteral("user-a"),
                                 QStringLiteral("task-2"), QStringLiteral("planter-1"), 0);
        QVERIFY(!cancelled.incomplete());
        cancelled.markIncomplete();
        QVERIFY(cancelled.incomplete());
        QVERIFY(cancelled.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 0));
    }

    // 代次推进后旧代次的迟到回调必须失效（同一 taskId 重建场景）。
    void generationBumpInvalidatesLateCallbacks()
    {
        const qint64 generation = 4;
        TaskCapability task(TaskCapability::Kind::Task, QStringLiteral("user-a"),
                            QStringLiteral("task-1"), QStringLiteral("planter-1"), generation);
        QVERIFY(task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), generation));

        // 锁屏/切用户会推进代次（SessionManager::finishTask 里 task->generation()+1）。
        task.bumpGeneration();
        QCOMPARE(task.generation(), generation + 1);
        QVERIFY2(!task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), generation),
                 "late callback from the previous generation was accepted");
        QVERIFY(task.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), generation + 1));

        // 重建时必须把"当前已推进到的代次"传进来，否则内部 generation_ 归 0，
        // 旧回调会被当成合法回调（SessionManager.cpp:1358-1365 的注释即为此）。
        TaskCapability rebuilt(TaskCapability::Kind::Task, QStringLiteral("user-a"),
                               QStringLiteral("task-1"), QStringLiteral("planter-1"),
                               generation + 1);
        QVERIFY(rebuilt.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"),
                                  generation + 1));
        QVERIFY(!rebuilt.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), generation));
    }

    // 空/损坏令牌：不得 crash，且对任何真实 scope 一律拒绝。
    void emptyOrCorruptTokenIsFailClosed()
    {
        const QStringList corrupted{
            QString(),                                                        // 空
            QString::fromLatin1(QByteArray("\0\x01\x02", 3)),                  // 内嵌 NUL
            QString::fromUtf8(QByteArray("\xff\xfe broken")),                  // 非法 UTF-8
            QString(4096, QChar(QLatin1Char('x'))),                            // 超长
            QStringLiteral("../../etc/shadow"),                                // 路径穿越形态
        };
        for (const QString &junk : corrupted) {
            TaskCapability token(TaskCapability::Kind::Task, junk, junk, junk, 0);
            QCOMPARE(token.originUserId(), junk);
            QVERIFY2(!token.canAppend(QStringLiteral("planter-1"), QStringLiteral("user-a"), 0),
                     "corrupted token accepted a real device scope");
            QVERIFY2(!token.canAppend(QStringLiteral("planter-1"), junk, 0),
                     "corrupted token accepted a real device scope with its own user");
            QVERIFY2(!token.canAppend(junk, QStringLiteral("user-a"), 0),
                     "corrupted token accepted a real user scope with its own device");
            // 代次不符同样拒绝（空令牌不是"任意代次"）。
            QVERIFY(!token.canAppend(junk, junk, 1));

            // 空字段令牌现在视为无效（TaskCapability 构造与 canAppend 双重失败关闭）；
            // 非空但"损坏"的值仍按值比较放行。
            // 锁住两条契约：空值不是通配符、非空值不放宽为跨 scope。
            if (junk.isEmpty())
                QVERIFY2(!token.canAppend(junk, junk, 0), "empty-field token must be invalid");
            else
                QVERIFY(token.canAppend(junk, junk, 0));

            // 撤销/推进代次/标记不完整在异常输入上同样不得 crash。
            token.bumpGeneration();
            token.markIncomplete();
            token.revoke();
            QCOMPARE(token.generation(), qint64(1));
            QVERIFY(token.incomplete());
            QVERIFY(!token.canAppend(junk, junk, 0));
            QVERIFY(!token.canReadHistory());
        }
    }
};

QTEST_GUILESS_MAIN(TaskCapabilityTest)
#include "task_capability_test.moc"
