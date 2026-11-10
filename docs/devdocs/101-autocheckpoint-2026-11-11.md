# v13：授权窗口内关闭自动 checkpoint（2026-11-11）

> v12 用 `immutable=1` 让 HV 在只读挂载上打开用户库；本轮修复其配套风险。

## 1. 问题

`immutable=1` 假设主库文件不变。但宿主在 5 min `db.grant` 窗口内持续写入用户库，
WAL 页数超过 `wal_autocheckpoint`（默认 1000 页）会触发自动 checkpoint，改写主库页；
HV 的 immutable 读没有锁保护，可能读到不一致数据。

## 2. 修复

- `UserDatabase::setAutoCheckpoint(bool)`：`PRAGMA wal_autocheckpoint=0/1000`；
- `HypervisorClient::sendDbGrant`：先关闭自动 checkpoint，再
  `wal_checkpoint(TRUNCATE)`，然后发授权；
- 授权窗口内自动 checkpoint 保持关闭，WAL 只在窗口内增长；下次授权前再次
  TRUNCATE；进程退出时 SQLite 关闭会 checkpoint。

## 3. 语义

- 授权时刻：主库是完整的（手动 TRUNCATE），HV 的 immutable 读不会与 checkpoint 竞争；
- 授权窗口内：新写入只在 WAL，HV 不可见（实时 record 仍走 IPC；补读是对账）；
- 下一个授权周期重新 checkpoint，WAL 不无限增长。

## 4. 验收

```sh
./user_database_test      # 23 passed（autoCheckpointCanBeDisabled）
./hypervisor_test         # 51 passed
./hypervisor_integration_test  # 7 passed
ctest --parallel 2        # 90/90
```
