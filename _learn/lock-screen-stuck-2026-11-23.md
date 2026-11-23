# 锁屏「正在解锁」卡死（2026-11-23）

## 现象

1. 自动锁定后，有时**还没输密码**就弹出「正在解锁」遮罩，然后卡住；
2. 输了密码后卡在「正在解锁」，遮罩上的进度条约 40%（`authStage === "verifying"`），
   数字键盘点不动，只能重启终端。

现场（Pi 4）确认：进程状态 `S (sleeping)`、主线程 `do_sys_poll`——**不是死锁**，
是 UI 状态卡在「忙碌」而没有事件把它清掉。

## 根因

`SessionGate.qml` 的解锁遮罩：

```qml
visible: gate.unlockingUi || sessionManager.unlocking
MouseArea { anchors.fill: parent }     // 遮罩吃掉全部输入
```

`unlockingUi` 在两处提交时置 `true`，但**只置位、从不复位**：

```qml
// 修复前
function onLoginFinished(error)  { gate.verifying = false; ... }   // ← 漏了 unlockingUi
function onUnlockFinished(error) { gate.verifying = false; ... }   // ← 漏了 unlockingUi
```

后果链：

- 解锁**成功**后 `sessionManager.unlocking` 归 false，但 `unlockingUi` 仍是 true
  → 遮罩不消失 → 遮罩的全屏 MouseArea 吃掉所有点击 → 数字键盘无响应 = 「卡死」；
- 这个残留值会跨锁定周期保留，所以下一次自动锁屏时遮罩**在没输密码的情况下**
  直接弹出来；
- 输入框里明明是 6 位点，点确认没反应，也是因为点击先被遮罩吃掉了。

第二个来源在 C++ 侧：`SessionManager` 的异步回调被代次检查拦下时**静默 return**，
不发任何完成信号：

```cpp
if (!authCallbackIsCurrent(attempt, generation, userId)) return;   // 修复前
```

只要没有「更新的一次尝试」接替，这次尝试的 `unlocking_` 就永远为 true，
QML 那边自然永远等不到 `unlockFinished`。

## 修复

1. **补上闭环**：`onLoginFinished` / `onUnlockFinished` 都清 `unlockingUi`、
   `pendingPin`、`pendingUser`。
2. **兜底定时器**（20 s）：只清 `unlockingUi` 不打断 KDF；到点且
   `sessionManager.unlocking` 已为 false 时强制收尾并提示「解锁超时，请重试」。
   `KdfClient` 自己的超时是 15 s，所以正常路径 20 s 内必然有结果。
3. **`SessionManager::releaseOrphanedAuth()`**：回调被代次拦下、且没有后继尝试
   （`attempt == authAttempt_`）时，复位 `unlocking_` 并补发 `loginFinished` /
   `unlockFinished`（带 `STALE`）。
4. `staleUnlockingReset()` 的窗口从 45 s 收到 20 s，与兜底定时器对齐——否则
   用户看到「请重试」却仍被「已有解锁在进行」挡回去，观感依旧是卡死。
5. 重复提交时给可读提示（「上一次解锁还在进行，请稍候」），不再静默吞点击。

## 验证

Pi 4 真机，`xdotool` 驱动：

| 场景 | 结果 |
| --- | --- |
| 连续 3 轮重启 → 输 `111111` → 确认 | 全部 `session: completeLogin code=OK`，进入首页，遮罩正常收起 |
| 错误 PIN（`111111` 以外） | 遮罩收起，回到 PIN 页，键盘可用，无残留 |
| 自动锁定（5 分钟无输入） | 锁屏页干净，**不弹遮罩** |
| 锁屏 → 输 `111111` → 确认 | 解锁成功，遮罩消失，进入界面 |

## 教训

「忙碌标记」必须在**每一个**结束路径上复位，包括「结果被丢弃」这种不显眼的路径。
这里两处独立缺陷叠加：QML 漏复位一次就足以永久卡住，而 C++ 的静默丢弃又堵死了
最后的出口。任何带全屏遮罩的忙碌态都该配一个与底层超时对齐的看门狗。
