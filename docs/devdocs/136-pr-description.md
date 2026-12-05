# PR：模块数据面打通 + UI 重构 + 工具链/契约补全 + 仓库整理（2026-12-06）

这个 PR 把本地相对 `origin/main` 的 420 条提交整理成可 review 的形态，按你的仓库规范做了归位与清理。
下面先说**用户能看到什么**，再说**工程上改了什么**，最后说**哪些没验证**。

## 1. 用户能感知的变化

**模块真的能用了。** 以前插上模块，界面上只是「已连接」四个字；现在助手页那一行会显示 `24.3 ℃ · 60 %RH · 300 lux` 这样的实时摘要。

**建议不再是空话。** 以前点「提建议」经常只回一句「暂无建议」，因为规则引擎的 5 分钟窗口里根本没有数据。根因有两层：模块上报的数据宿主没落库，页面也不写库，所以窗口永远是空的。现在模块页开着就会每 30 秒自己记一帧，建议链路才有输入。

**点「提建议」不会再断连。** 以前点一下，模块连接会掉线再自动重连。查下来是宿主在给边上发数据时会临时装配 mTLS 客户端证书，和模块那条 TLS 连接在同一个 OpenSSL 运行时上互相踩，模块侧下一次读就抛 `expecting an rsa key`。改成装配一次、缓存复用之后不再复现（同一现象此前 3/3 稳定出现）。

**设置页的图标不再变成拼图。** 有几处 `iconName` 写了图标库里的名字，但对应 SVG 文件不存在，渲染层会统一退化成「拼图」占位——「文案模型」的星标和「互联网」的地球都是这个原因，一直没人认出来。

**音乐服务能起来了。** `server.cjs` 里 `require('@neteaseapireborn/api/server')` 少写了 `.js`，而这个包的 `package.json` 没有 `exports` 子路径，新版 Node 会直接 `Cannot find module`。表现是音乐页转十秒钟然后报错。

## 2. 模块开发侧

- **模块下行通道修好了**：`send_data` 以前被实现成「发一条上行 sample」，模块页发出的命令会污染自己的数据。现在走真正的下行 `reportDownlink`。
- **每台设备自己的 TLS 身份**：以前所有 S3 模块共用仓库里预置的那把 module 80 私钥，拆一台等于拿到全体身份。现在首次启动在 NVS 生成 P-256 自签证书、CN 用十进制 module_id，指纹经 `module_config.pin_sha256` 上报做首次信任登记。盆栽、小天、参考实现三处都改了。
- **工具链清理**：`module-devkit/README.md` 里「LAN 数据面还是裸 TCP」的说法是错的（早就是 TLS 1.2+ 服务端）；`send_data` 被写成上行通道（方向反了）；「宿主九个回调全部实现」也不对——worker 模式下 `send_control` 直接返回 -1、`publish_action` 是空实现。这些都会把人带到错的做法上，已按代码实际行为重写。
- **模板能跑通了**：模板生成的工程以前有三个坑——页面只读一个永远为空的表（没有落库）、固件缺 `main/idf_component.yml`（mdns 组件解析不到，构建直接失败）、分区表只有 1 MB（加完 TLS 和 mdns 是 1.15 MB，装不下）。三处都修了，并用 `init` 生成实例后完整编译验证过。
- **数据胶囊 `summary`**：manifest 的 record 里不写这个字段不会报错，但助手页那一行只会显示状态词。模板和示例都补上了。

## 3. 契约

新增 `contracts/`（上游没有）。`orpi.telemetry.v1` 补了 `label` / `unit` / `table` / `package_id` / `decimals` 五个可选字段和 `privacy.suppressed`——边侧早就在消费它们，端这边不声明的话，端一想上报就会被自己的契约拒掉。`data_schema` 的 `kv_keys` 放宽成 `^[A-Za-z0-9_.-]{1,64}$`，与宿主 `kvKeyIsValid()` 对齐（代码是有意放宽的，契约比它严会导致合法的 manifest 被 CI 拦下）。

**没有动 `k` 的 `minimum: 5`。** 端和边都支持把它降到 1 做单机联调，但那是调试档，不是产品口径，`contracts/README.md` 里写清了四个后果（两端必须同降、边库已落库的行不可逆、云侧不过滤、k=1 等于没有匿名性）。

## 4. 仓库整理（按你的规范）

| 动作 | 内容 |
|---|---|
| 目录归位 | 删掉 `sdk/`（你在 #73 删过），`sdk/esp-firmware/esp/` 提升为根 `esp/`，`sdk/esp-firmware/archive/` 移到根 `archive/` |
| 删构建残留 | `debian/` 下 6 个 debhelper 中间态（内容是 **amd64** 残留，而项目只出 arm64；`.gitignore` 本来就声明要忽略）、`.git-commit`（零引用） |
| 删过期文档 | `deb-packaging/known-issues.md`（`docs/known-issues.md` 的过期子集，第 5 节结论已被推翻） |
| 删零引用 QML | `AboutInfoRow` / `AppSection` / `BrowserJoystick` / `MusicModeButton`（QML、C++、测试、脚本四处全零引用） |
| 修错误引用 | `MODULES.md` 写的 `esp/modules/` 不存在（实际 `esp/S3_Pi_Module/`）、`docs/handover.md` 让人跑一个不存在的 `sdk/install.sh`、CI 注释说 UI 测试「当前 FAILED」而文档里已记 12-05 实测通过 |

`docs/devdocs/` 从 53 续编到 136，没删任何历史（照 `docs/devdocs/README.md` 的约定）。其中 `v5`~`v19` 那批是逐轮修复流水账，文件头统一加了状态行，正文不动。

## 5. deb 打包

**改成了两个入口**，因为两个架构的 Qt 来源完全不同：

```sh
sudo ./build_scripts/build_deb.sh          # 本机架构（x86_64），Qt 取 /opt/Qt/6.5.3/gcc_64
sudo ./build_scripts/build_deb_arm64.sh    # 交叉 arm64，Qt 取 toolchain/qt-6.5.3-aarch64/
```

**两个包都把 Qt 打进 `/opt/orange-pi-terminal/qt`**，原因是 Debian 12 源里只有 Qt 6.4，而本项目基线是 6.5.3；让安装时再去拉 Qt 在离线/内网环境里必然失败。`debian/rules` 里本来就按 `DEB_HOST_ARCH` 分了交叉/本机两条路，这次把 `stage-deb.sh` 的 Qt 来源也按架构分支了。

修掉的具体阻塞：

- `stage-deb.sh` 引用的 `orange-pi-net-proxy.service.d/10-policy-bootstrap.conf` **全仓不存在**，`set -e` 下会当场退出，导致后面 polkit 规则、policy、图标、lintian overrides 全装不进去。
- Qt 解包只认分卷 `.part00`，手里只有单文件时会去联网重下 13 个分卷、还读不到本地文件。现在两种形态都认。
- `Depends` 补了 `pkexec`（Debian 12 已从 polkitd 拆出，缺它两条提权链路 100% 失败）、`libvlc5` / `vlc-plugin-base` / `libgstreamer1.0-0` / `libgstreamer-plugins-base1.0-0` / `libmbedx509-1`（缺了 `libterminal_ui.so` 直接加载失败，程序起不来）、整套 xcb 与 WebEngine 依赖、`fonts-noto-cjk`（中文界面）、`ffmpeg` / `espeak-ng` / `avahi-utils` / `udisks2` / `network-manager`。
- `postinst` 以前只做 `systemctl --global enable`。现在会建 `/usr/lib/orange-pi-terminal/modules`（宿主和 worker 都写死这个路径，缺了模块装不进、worker 因 `ReadOnlyPaths` 指向不存在路径直接启动失败）、`/var/lib/orange-pi-terminal/{users,exports}`、`/etc/orange-pi-terminal`，并把 `net-egress.sh` 装到 `orpi-egress.service` 要求的 `/usr/local/sbin/orpi-net-egress.sh`。`net-proxy` 与 `orpi-egress` **故意不 enable**（空策略会拒光所有出站流量），`file-daemon` 会 enable。

提权按「装的时候输一次密码，之后免密」：`polkit` 策略里 `allow_active=yes`，`pkexec` 只对固定的 helper 绝对路径放行，这条是原本就对的，问题只在 `pkexec` 这个包没被声明。

## 6. 验证状态

| 项 | 状态 |
|---|---|
| x86_64 编译 | ✅ 370/370 目标，`STARTUP_READY` |
| 程序运行 | ✅ 界面、登录、音乐扫码流程都正常 |
| 模板业务逻辑测试 | ✅ `ctest` 100% 通过 |
| 模板固件编译 | ✅ `idf.py build` 通过（1.15 MB / 0x177000 分区） |
| 契约校验 | ✅ `check_contracts.py --check` 通过 |
| deb 实际出包 | ⚠️ **未验证**——开发机是 Arch 系，没有 `dpkg-buildpackage` / `debhelper`。脚本只做了语法检查（`bash -n` / `sh -n`），需要在 Debian 12 上跑一次 |
| arm64 实机 | ⚠️ **未验证**——树莓派和模块已断开 |
| S3 参考实现身份改造 | ⚠️ 只编过，没烧到实机（README 里标注了） |

## 7. 需要你拍板的两件事

1. **`contracts/` 要不要留在端仓**。你在 `docs/architecture/v2.3-实现差异.md` 里把「端仓没有 contracts/」列为未做项，所以我按补齐的思路加进来了。如果更希望放到边仓或独立仓，我搬。
2. **`docs/agent-handover.md`** 和你已有的 `docs/handover.md` 定位重叠（一个回答「东西在哪」，一个回答「换台机器怎么跑」）。我倾向合并进 `handover.md`，但改动量大，先留着等你决定。
