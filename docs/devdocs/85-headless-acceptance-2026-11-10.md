# §11.1 无头模式与 10 用户轮换（2026-11-10）

## 1. 实现

新增可执行 `orange_pi_terminal_headless`（`src/app/HeadlessMain.cpp`）：

- `QCoreApplication`，**不创建 QML 引擎**；
- 复用 `security::UserService/AuthService/SessionManager` 与 `HypervisorClient`；
- 参数：`--data-root`、`--users`（默认 10）、`--interval`（默认 30 s）、
  `--pin`（默认 `246810`，≥6 位）、`--rounds`（0=无限）；
- 首次运行创建管理员 + 普通用户（已存在则复用），每轮按名单轮换：
  `logout()` → `login(userId, pin)` → `HypervisorClient` 自动重连/hello；
- `ORANGE_PI_USER_DB_ROOT` 指向 `<data-root>/users`，10 个用户的库互相隔离。

## 2. 实测（10 用户 × 1 轮，5 s 间隔）

```
用户数=10，轮换间隔=5 s，轮数=1，根目录=/tmp/orpi-headless-10
active user=… (1/10) db=open   …   active user=… (10/10) db=open
完成 1 轮，退出
```

- `/tmp/orpi-headless-10/users/*/data.db` 共 **10 个**（隔离成功）；
- 每个用户 `db=open`；`HypervisorClient` 状态在 `waiting_login → connecting → ready` 间正常切换；
- 30 s 生产间隔下不会触发 `AuthService` 的 `RATE_LIMITED`（1 s 间隔测试时出现，属预期防爆破）。

## 3. 已知问题

- 运行时偶发 `QCoreApplication::postEvent: Unexpected null receiver`（`AuthService`
  异步回调在无事件循环窗口期投递）；不影响登录/库/ HV 链路，已在 84 记录。
- 二进制仍链接 `terminal_core`（含 Qt Quick 库），但**不创建** `QQmlApplicationEngine`，
  运行期不加载 QML；进一步拆出纯 core 目标属于后续优化。

## 4. 构建与安装

CMake：

```cmake
qt_add_executable(orange_pi_terminal_headless src/app/HeadlessMain.cpp)
target_link_libraries(orange_pi_terminal_headless PRIVATE terminal_core)
install(TARGETS orange_pi_terminal_headless RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
```

## 5. 复现

```sh
LD_LIBRARY_PATH=/opt/Qt/6.5.3/gcc_64/lib .orpi-test-build/orange_pi_terminal_headless \
  --data-root /tmp/orpi-headless --users 10 --interval 30 --pin 246810 --rounds 1
```
