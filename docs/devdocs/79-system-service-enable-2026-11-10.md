# 系统级 hypervisord 启用与部署修复（2026-11-10）

> 补 §4.1 残余：系统级 socket 长期 disabled，本次在 `orpi-hypervisor` 组生效后启用并实测。

## 1. 结果

| 项 | 状态 |
|---|---|
| `hypervisord.socket` | enabled + active |
| socket 路径 | `/run/mt-hypervisor/hypervisor.sock` |
| 权限 | `srw-rw---- root:orpi-hypervisor`（0660） |
| 普通用户 health | ✅ `identity.ready=true`、`analytics.ready=true`、`clock.source=steady_clock` |
| 签名 hello | ✅ 用 `/var/lib/orpi-hypervisor/device-key` 现算 HMAC → `signed=true`、session 回显一致 |
| state | `/var/lib/orpi-hypervisor`（device-salt / device-key / analytics.db / audit.jsonl） |

## 2. 三个部署问题与修复

### 2.1 DynamicUser 与 socket 组冲突

`DynamicUser=yes` 时 systemd 把 socket 放进 `/run/private/mt-hypervisor`（0700），
`orpi-hypervisor` 组成员无法遍历目录，连接 EACCES。

修复：移除 `DynamicUser`，服务以静态 root 运行，`Group=orpi-hypervisor`；
socket unit 的 `DirectoryMode=0755` + `SocketGroup=orpi-hypervisor` 生效。

### 2.2 device-key 读不到

`StateDirectoryMode=0700` + 目录 `root:root` 让宿主读不到 device-key。

修复：`StateDirectoryMode=0750`、`Group=orpi-hypervisor`，目录 `root:orpi-hypervisor`；
daemon `writeDeviceKeyFile()` 在 root 下把 key `chown` 到组，权限 0640。

### 2.3 安装后 rpath 缺 Qt / SQLCipher

直接 `cp` 二进制会保留构建时 rpath（Qt + 工作区 deps），`ProtectHome=yes` 下不可达。

修复：
- 构建目录配置 `-DCMAKE_INSTALL_PREFIX=/usr`，`cmake --install --prefix /usr`；
  `hypervisord` 的 `INSTALL_RPATH=/usr/lib/x86_64-linux-gnu/orange-pi-terminal`；
- Qt 库路径用 `patchelf --set-rpath` 追加 `/opt/Qt/6.5.3/gcc_64/lib`
  （目标机若用系统 Qt，可只保留安装树路径）。

## 3. 当前运行拓扑

- 系统级：`/run/mt-hypervisor/hypervisor.sock`（宿主优先连接）；
- 用户级：`$XDG_RUNTIME_DIR/mt-hypervisor/hypervisor.sock` 当前 inactive
  （系统级可用后不再需要，宿主探测顺序保证回退）。
- `/usr/bin/orange_pi_terminal` 已由 `cmake --install --component TerminalRuntime` 更新到最新构建。

## 4. 验证命令

> 已被 `89-p2-hardening-2026-11-10.md` 取代：单元名迁移为 `mt-hypervisor.socket`；
> 旧 `hypervisord.socket|service` 由安装脚本停用并删除。

```sh
systemctl is-enabled mt-hypervisor.socket      # enabled
systemctl is-active mt-hypervisor.socket       # active
ls -l /run/mt-hypervisor/hypervisor.sock       # 0660 root:orpi-hypervisor
python3 tools/... # 任意 IPC 客户端发 health
```

## 5. 残余

- 系统级 `--require-hello-sig` 仍未开启：签名能力已验证，开启只需单元加参数；
  建议在下一批与"宿主统一用系统级 socket"一起打开。
- `hypervisord.service` 的 `RuntimeDirectoryPreserve` 与 socket 目录同路径，
  已在 70 加保护；本次复测无 socket 被删现象。
