# 本机比赛模块产物（固件已移除）

> **2026-12-14 更新：本目录下的 `firmware/` 已删除。**
>
> 原因：那两份 bin（`module_firmware.bin` / `partition-table.bin`）是 **API v2 时代**
> 的构建产物，带本机私有 provision 配置，而且与当前 devkit 的
> **API v3 / Qt 6.5.3** 宿主不兼容。留着它只会让下一个人把它当成"最新固件"刷进去，
> 然后花几小时排查一个根本不存在的链路问题（本次就是这样踩的）。
>
> **要构建模块固件，请用 `modules/smart-planter/esp/`**，那是唯一受支持的
> 构建入口：它按 devkit SDK 的 `module_firmware` 目标组织，产出与设备当前
> 分区表（`nvs 0x9000/0x6000`、`factory 0x10000/0x177000`）一致的镜像。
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
