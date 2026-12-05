# 系统级强制签名 hello（2026-11-10）

> 单元名已在 `89-p2-hardening-2026-11-10.md` 迁移为 `mt-hypervisor`；本记录的签名机制不变。

> 补齐 §4.1 最后一项：系统级 `--require-hello-sig` 已开启并实测。

## 1. 变更

`packaging/hypervisord.service` 的 `ExecStart` 增加 `--require-hello-sig`：

```
/usr/libexec/orange-pi-terminal/hypervisord --systemd-socket --no-peer-uid-check \
  --require-hello-sig --rules ... --outbox ... --state-dir /var/lib/orpi-hypervisor
```

已安装到 `/etc/systemd/system/hypervisord.service`，`daemon-reload` + socket 重启。

## 2. 验证（普通用户，`orpi-hypervisor` 组）

| 用例 | 结果 |
|---|---|
| `health` | ✅ `hello_signature=required` |
| 无签名 `hello` | ✅ `NOT_AUTHORIZED` |
| 用 `/var/lib/orpi-hypervisor/device-key` 现算 HMAC 的 `hello` | ✅ `ok=true`、`signed=true`、session 回显一致 |

`device-key` 为 `-rw-r----- root:orpi-hypervisor`，目录 `0750`，宿主用户属组可读。

## 3. 宿主行为

`HypervisorClient::ensureIdentity()` 读取顺序：

1. `ORANGE_PI_HV_DEVICE_KEY_FILE`；
2. `/var/lib/orpi-hypervisor/device-key`（系统级共享）；
3. `<state-dir>/device-key`（用户级）；
4. 本地 device-salt 派生（兼容旧部署）。

读到后 `signHello(device_key, session|uid|exp)`；系统级 daemon 只接受带签名的 hello。

## 4. 残余

- 用户级 socket（`$XDG_RUNTIME_DIR/mt-hypervisor/hypervisor.sock`）当前 inactive；
  若恢复用户级部署，`hypervisord.user.service` 未加 `--require-hello-sig`，
  仍接受旧形态（开发便利），生产以系统级为准。
- 证书/密钥轮换不在本轮范围。
