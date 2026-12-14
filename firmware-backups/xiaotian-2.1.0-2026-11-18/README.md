# 啸天红外护栏 v2.1.0 固件备份（设备直连形态，已弃用）

- **构建时间**：`Nov 18 2026 03:02:20`（镜像内嵌 `esp_app_desc`）
- **version**：`2.1.0`；**project_name**：`xiaotian_io4_probe`
- **形态**：设备直连 —— 模块自建 `esp_https_server`，HTTPS 8443 `/v1/rpc`，
  `module_config` 带 `business_adapter=xiaotian_https_v2` / `https_port=8443`
- **来源**：`projects/xiaotian-pogo/firmware/artifacts/`（2026-11-18 在 Windows
  `S:\esp\xiaotian-pogo-v21-1118` 构建；已烧到 MAC `d8:85:ac:d6:1d:c0`）

## 文件

| 文件 | 大小 | 说明 |
|---|---:|---|
| `xiaotian_io4_probe.bin` | 967,632 | 应用镜像（factory，烧 `0x10000`） |
| `bootloader.bin` | 20,832 | `0x0` |
| `partition-table.bin` | 3,072 | `0x8000` |
| `flasher_args.json` | 842 | 原始烧录参数 |
| `SHA256SUMS` | — | 三个 bin 的 sha256 |

`sha256.json` 原始记录的值与本目录 `SHA256SUMS` 一致。

## 为什么仓库里不再保留这些 bin

2026-12-14 复核确认：设备直连形态与当前标准模块方向冲突，留着会被误当成
“最新固件”烧错板。二进制统一收进本目录，`projects/xiaotian-pogo/firmware/artifacts/`
只保留 `sdkconfig.verified` 作为构建配置证据。

新固件在 `modules/xiaotian/firmware/`（标准模块形态，LAN TLS 4580）。
