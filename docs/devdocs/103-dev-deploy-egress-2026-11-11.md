# 开发机部署不再启用出口白名单（2026-11-11）

> 事故与修复记录。真机（aarch64）行为不变，只改开发机（x86_64）路径。

## 1. 现象

2026-11-11 02:32 在本机跑完 `deploy_pi.sh` 后，整台机器的出站流量被拒：

- 浏览器、微信全部无法联网；
- `curl https://www.baidu.com` 2 ms 内 `Connection refused`；
- DSH 也跑在 `user@1000.service/app.slice` 下，被一并拒绝。

## 2. 根因

`deploy_pi.sh` 第 5 步无条件 `systemctl enable --now orpi-egress.service`，
该单元按 cgroup 绑定：

```
user.slice/user-1000.slice/user@1000.service/app.slice
```

规则只放行回环（本地代理 34001–34007）与局域网，其余 TCP reject with reset、
UDP drop。设计意图是约束终端进程树，但 **app.slice 是整个用户会话的父级**，
于是用户自己的所有 GUI 程序（含 DSH）都被拒。

脚本注释里选 app.slice 的理由是“绑具体 unit 时 unit 重启后 cgroup 重建、规则
静默失效”，这个权衡在真机 kiosk 上成立；开发机上终端是手动启动的，绑 app.slice
必然误伤。

## 3. 修复

`build_scripts/deploy_pi.sh`：

- 新增 `ENABLE_EGRESS` 判定：所有 x86 设备（`x86_64`/`i386`/`i686` 等）一律视为
  开发机、不启用；其它架构（`aarch64`/`armv7` 等）视为终端真机、启用。可用
  `ORPI_ENABLE_EGRESS=0/1` 强制覆盖。
- 开发机路径额外做清理：`systemctl disable` + `stop`，若 `nft list table inet
  orpi_egress` 仍存在则 `nft delete table`，把历史部署留下的规则删掉。
- 自检从 `chk "orpi-egress 规则"` 改为条件输出，开发机打印
  `[skip] orpi-egress 规则（开发机不启用出口白名单）`，不算失败项。
- 头部注释与用法同步说明。

单元文件与 `net-egress.sh` 仍然安装到系统，真机随时可用；只是开发机不再自动
启用。

## 4. 验收

| 项 | 结果 |
|---|---|
| `bash -n deploy_pi.sh` | 通过 |
| 本机重跑部署 | 自检 `[skip] orpi-egress 规则`，其余全 `[ok]` |
| `systemctl is-enabled orpi-egress` | `disabled` |
| `systemctl is-active orpi-egress` | `inactive` |
| `nft list tables \| grep orpi` | 无 `orpi_egress` |
| `curl https://www.baidu.com` | 200 |
| `verify_install.sh` | 全绿 |

## 5. 真机注意

- 非 x86 的真机（Orange Pi / Pine64 / Rock64 等）上仍会启用 `orpi-egress`，
  行为与之前一致；
- 如果在 ARM 开发机上调试、不希望被拦截，用
  `ORPI_ENABLE_EGRESS=0 sudo build_scripts/deploy_pi.sh <build>`；
- 手动临时恢复：`sudo systemctl stop orpi-egress && sudo
  /usr/local/sbin/orpi-net-egress.sh remove`。
