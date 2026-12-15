# artifacts（v2 历史产物）

> **2026-12-15 例外：**`smart-planter-3.0.0/signed-package/` 已按当前 v3 源码重新构建并用现有私钥签名，
> 不再是 v2 包。其余历史产物仍按下面的 v2 说明处理。

本目录保留 2026-11 之前的 **API v2** 签名包和比赛构建产物，只用于追溯：

- 当前 devkit 已升级到 **API v3 / Qt 6.5.3**（`platform_api=2`、`min_host_api=3`、
  `data_schema`），这些 v2 包不能装到 v3 宿主；
- 对应的签名私钥不在仓库里，本轮不重新签名；
- 重新生成可信包前不得对外分发本目录内容。

新的 v3 包请从模块工程重新构建、签名，再按 `docs/PHYSICAL-PI-TEST.md` 验收。

## 2026-12-14：`smart-planter-3.0.0/firmware/` 已删除

那两份固件 bin（`module_firmware.bin` / `partition-table.bin`）属于 API v2 时代、
带本机私有 provision，且不能装到 v3 宿主。留着它反复被误当成"最新固件"。

**要构建模块固件，唯一受支持的入口是 `modules/smart-planter/esp/`。**
需要回滚设备时用仓库外的 `firmware-backups/planter-7c4fad1cc074-20261214/`。
本目录只保留 `signed-package/`（Pi 公钥可验证的插件包）与 `validation.json`。
