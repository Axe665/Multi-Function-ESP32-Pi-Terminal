# 部署脚本补全（2026-11-10）

## 1. deploy_pi.sh 现在覆盖 HyperVisor

`build_scripts/deploy_pi.sh` 在 systemd 单元步骤后调用
`pi_terminal/packaging/install-hypervisord-system.sh "$BUILD/hypervisord"`：

- 创建/确认组 `orpi-hypervisor`，把 `$SUDO_USER` 加入组（需重新登录生效）；
- 安装 `hypervisord` 到 `/usr/libexec/orange-pi-terminal/`；
- 安装规则到 `/usr/share/orange-pi-terminal/hypervisor-rules.default.json`；
- 安装 `hypervisord.socket` / `hypervisord.service` 到 `/etc/systemd/system/`；
- 安装 sysusers 到 `/etc/sysusers.d/hypervisord.conf`；
- `daemon-reload` + `enable --now hypervisord.socket`；
- 若存在 `patchelf` 且 `$ORPI_QT_LIB`（默认 `/opt/Qt/6.5.3/gcc_64/lib`）可用，
  自动把 Qt 目录追加到 `hypervisord` 的 rpath；否则在缺库时打印提示。

失败不阻断整体部署（打印错误，其他组件继续）。

## 2. 依赖顺序

1. `cmake --install --prefix /usr`（deploy 第 1 步）提供 `/usr/lib/x86_64-linux-gnu/orange-pi-terminal/libsqlcipher.so*`；
2. `hypervisord` 的 `INSTALL_RPATH` 指向该目录（CMake 已设 `CMAKE_INSTALL_PREFIX=/usr`）；
3. Qt 库由目标机系统包或 `/opt/Qt/.../lib` 提供；开发机用 `patchelf` 追加（见 79）。

## 3. 新机器部署后的手动步骤

```sh
sudo build_scripts/deploy_pi.sh <build-dir>
# 退出并重新登录（orpi-hypervisor 组生效）
systemctl is-active hypervisord.socket
ls -l /run/mt-hypervisor/hypervisor.sock      # 0660 root:orpi-hypervisor
```

用户级单元（`hypervisord.user.*`）只用于开发机，不进入系统部署。

## 4. 验证

- `bash -n build_scripts/deploy_pi.sh` 通过；
- 本机已按同一脚本手工执行过对应步骤（79/80 的实测即该路径）。

## 5. 残余

- `install-hypervisord-system.sh` 不处理 Qt 路径（目标机若无系统 Qt，需要像 79 一样 patchelf 或设置 `LD_LIBRARY_PATH`）；
- 三台真机仍需按 76 的验收清单执行。
