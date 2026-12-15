# 本机比赛模块产物（固件已移除）

> **2026-12-15 更新：`signed-package/` 已按当前 v3 源码重新构建并签名。**
> 旧的 v2 包 manifest 缺 `platform_api`/`network_api`/`file_api`/`data_schema`，
> v3 宿主在 `loading_plugin` 前会报
> `platform/network/file API declaration missing or unsupported`；
> 新包字段与哈希见 `validation.json` 的 `v3_manifest_rebuild`。
> 现场序列号 `5CF8047843` 当前跑的是旧 `module_firmware` 形态
> （PR #75 `41c97cc` 线，NVS 命名空间 `planter_id`），本轮只在该来源上补
> 触点重发与 DET 修复。`modules/smart-planter/esp` 是 `s3module_id` 新线，
> 直接刷到这台会更换 TLS 身份，必须先做 NVS 迁移。

> **2026-12-14 更新：本目录下的 `firmware/` 已删除。**
>
> 原因：那两份 bin（`module_firmware.bin` / `partition-table.bin`）是 **API v2 时代**
> 的构建产物，带本机私有 provision 配置，而且与当前 devkit 的
> **API v3 / Qt 6.5.3** 宿主不兼容。留着它只会让下一个人把它当成"最新固件"刷进去，
> 然后花几小时排查一个根本不存在的链路问题（本次就是这样踩的）。
>
> **新线模块固件的构建入口是 `modules/smart-planter/esp/`**（`s3_pogo_device`，
> NVS `s3module_id`）；它按 devkit SDK 组织，产出与设备当前分区表
> （`nvs 0x9000/0x6000`、`factory 0x10000/0x177000`）一致的镜像，但不会自动
> 复用旧 `planter_id` 身份。现场旧机的可复现代码见上方 PR #75 `41c97cc` 说明。
>
> 设备原始固件的完整 16 MB 备份保存在仓库外的
> `firmware-backups/planter-7c4fad1cc074-20261214/`，需要回滚时用它，不要用本目录。

## 仍然保留的内容

- `signed-package/`：Pi 当前公钥可验证的模块包，包含 ARM64 插件及所有 QML 页面。
- `validation.json`：哈希与验证范围（已去掉 firmware 两项）。

适用目标：序列号 `5CF8047843` 的现有 ESP32-S3 模块板、16MB Flash、0x10000 应用起址、
0x177000 应用分区。不可刷控制桥或未核对的其他设备。

## 私有配置与分发

`signed-package/` 里的包带有本机私有 provision 配置，目录仅供本机比赛联调。
**本目录虽已列入 `.gitignore`，但这些文件早已被 Git 跟踪**，`.gitignore` 对已跟踪
文件无效，因此它们仍随仓库分发（即 B-07 发布阻塞项）。在受控核查与必要凭据轮换
完成前不得再分发。SDK 示例源码不含这些私有配置。

完整功能与未接线的供电检测限制见 [智能盆栽说明](../../../modules/smart-planter/README.md) 和
`VALIDATION.md`。软件休眠不是物理断电。
