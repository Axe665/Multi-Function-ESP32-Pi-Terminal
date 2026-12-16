# AGENTS.md — 模块 `@MODULE_NAME@`（id `@MODULE_ID@`）

这是由 `module-devkit` 生成的模块工程。先读本文件和 `README.md`，再改代码。

## 工作流程

1. 开发机可无 Pi 跑完：`init → validate/schema → test → build → package-sign → verify → mock →
   firmware`。优先用 CLI 串起来：
   ```sh
   python3 <devkit>/module_devkit.py quickstart . --non-interactive --transport LAN
   ```
   已有工程上重跑可加 `--stop-after <step>`；也可单独调用同名子命令。
2. 改完代码至少重跑 `validate`、`schema check`、`test`、`build`；改打包/版本后重跑
   `package-sign`、`verify`、`mock`。
3. 提交前确认 `git status` 不包含 `.devkit/`、`build*/`、`dist/`、`embedded_package.*`、
   `sdkconfig*`、`*.pem` 或任何真实 token/密码/私钥。

## 硬边界

- **宿主 ABI 固定**：实现 `pi_module_api.h` v3；不要改 `pi_module_api.h`、宿主传输层或桥板协议。
- **开发密钥只在本机**：`.devkit/keys/` 下的私钥、开发 token、开发 sdkconfig 均已 gitignore，
  不复制进仓库、固件、日志或提交。开发包不能直接安装到生产 Pi，除非生产 Pi 显式信任开发公钥；
  生产交付必须用生产私钥重新签名。
- **上下行方向不要写反**：模块上行数据走 `module_data_service_publish` / 宿主
  `emit_event`/`publish`；宿主下行命令经 `module_data_service` 的 command callback 到达。
  上行不等于落库，页面必须 `appData.append(record, fields)`。
- **data_schema**：新增/改名记录或字段先更新 `manifest.json.data_schema`，再改代码/QML；
  运行 `schema check`。保留字段 `valid`/`recorded_at`/`source`/`invalid_reason` 不能声明为业务字段。
- **模板建议逻辑**：打开建议视图只展示已有内容/加载历史，只有显式点击生成按钮才发起请求；
  不要把 `openAdvice()` 改回自动 `requestAdviceNow()`。
- **mock 边界**：`mock` 的 LAN/TLS 闭环只覆盖 `session_open`/`package_get`/`data` 协议与包下载，
  不模拟真实 ESP32 射频、BlueZ/GATT、SMP 加密或真机 WiFi 热点。BLE/双模的真实链路必须按
  `module-devkit/docs/PHYSICAL-PI-TEST.md` 在真机验收；不要把本地 mock 结果写成 BLE 实机通过。
- **四模式**：`firmware-build.sh` 的 `LAN`/`BLE`/`DUAL_BLE_FIRST`/`DUAL_LAN_FIRST` 与
  `module-transport-v1` 的 `transport_mode`/`package_transport` 映射必须一致；双模只在链路故障时
  回退，安全/身份失败不回退。生产固件应嵌入 `--arch aarch64` 的签名包。
- **不要刷写或连接真机**，除非用户明确授权并确认目标；本工程默认只做离线构建与本地 mock。
