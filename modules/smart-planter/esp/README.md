# 智能盆栽 · 环境看板 模块固件

> 模块：智能盆栽 · 环境看板 ｜ id 80 ｜ 形态：完整双端（ESP + 主机 + QML）

本工程已合并 `module-devkit/examples/smart-planter/firmware/`（该目录已随 2026-12 仓库整理移除）中完成并实测的模块业务代码，是仓库内正式维护入口。

## 数据面身份（2026-12-05 变更，未实机验证）

以前这里用编译期 `MODULE_TLS_PIN_SHA256` + `module_tls_identity.h` 里的**预置证书**
（CN=80，`pi_terminal/.desktop/tls/80/`），结果是所有 S3 模块共用同一把私钥——
拆一台就等于拿到全体身份。

现在改成和 `examples/smart-planter`、`projects/xiaotian-pogo` 一致的做法：

- 首次启动在 NVS（namespace `s3module_id`，键 `cert` / `key`）生成 P-256 密钥对，
  自签 `CN=<十进制 module_id>` 证书，私钥不出设备；
- 指纹 `SHA256(证书 DER)` 在 `module-transport-v1` 帧里随 `pin_sha256` 上报，
  Pi 侧做首次信任登记（TOFU）；
- `module_data_tls_set_identity()` 必须在第一次 `module_data_service_start()` 之前调用
  ——`module_data_tls` 在首次 accept 时就锁定配置，start 之后再注入无效。

`CONFIG_ESP_MAIN_TASK_STACK_SIZE` 相应从 8192 提到 **16384**：mbedtls 在 `app_main`
里生成证书需要更大的主任务栈，栈不够会以 `A stack overflow in task main` 重启，
而错误现场离原因很远。

**验证状态：只做过 `idf.py build`（能编过），没有烧到实机跑过。** 真机验收时重点看
两条日志：`generated per-device TLS identity CN=80` 和 `data-plane identity ready pin=…`，
然后确认 Pi 侧能进 `ready`。在此之前不要说这个改动已验证。


- `main/main.c`：传感器数据、电量及供电状态组包、固定 LAN/BLE、包读取器、LinkIt任务。
- `components/lcd_st7789/`：当前标准板 LCD 驱动。
- `components/ui_env/`：240×240纯黑简体中文LCD，Noto SC/Roboto灰阶字体，未知供电不再标成 USB；包含字体来源、许可和像素测试。
- `components/power_guard/`：可靠来源及新鲜数据下的持续低压保护。
- `../shared/pi_sensor_device/`：传感器和电量计。
- `../shared/lvgl/`：LVGL运行库。

主机插件/QML 保留在 `module-devkit/examples/smart-planter/`，不混入 ESP 执行代码。配包工具仍使用独立 SDK，签名包经 `PI_MODULE_PACKAGE_DIR` 输入本工程。

构建与安全边界见 `../README.md`。中文LCD布局、RGB565传输约定及回归入口见 [LCD设计说明](components/ui_env/LCD-DESIGN.md)，字体许可与再生成说明见 [字体说明](components/ui_env/fonts/README.md)。

中文LCD已在此前任务中更新模块应用；本次仅归并和整理，不覆盖已有sdkconfig、不烧录、不重启Pi。SDK示例的对应副本通过仓库同步工具导出，不作为另一个独立维护分支。
