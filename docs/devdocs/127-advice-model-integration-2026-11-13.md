# 端侧文案模型接入（advice-270m，2026-11-13）

按《端边云技术方案 v2.3》§4.3「文案生成」接入两个 GGUF 模型：

| 档位 | 文件 | 体积 | 词表 | 参数量 | 说明 |
|---|---|---|---|---|---|
| full | `advice-270m-q4_0.gguf` | 239 MB | 262,144 | 268.1 M | 完整版，语句更自然 |
| fast | `advice-270m-pruned-q4_0.gguf` | 81 MB | 39,504 | 125.6 M | 词表裁剪版，生成更快 |

两份模型都来自 `advice-270m-delivery.tgz` / `advice-270m-pruned-delivery.tgz`；
完整版 sha256 `cf66dcf7…` 与包内 `manifest.json` 一致。模型文件放
`pi_terminal/models/advice/`，**不入库**（320 MB 超 GitHub 单文件限制，见 .gitignore），
安装时由 CMake 规则复制到 `share/orange-pi-terminal/models/advice/`。

## 代码接入

| 层 | 改动 |
|---|---|
| `AdviceTextWriter` | 新增 `setModelVariant("full"/"fast")`：按档位选 gguf（找不到时回退目录第一个），切换时重启常驻子进程 |
| `HypervisorEngine` | 新增 IPC 方法 `advice.set_model`（`{"variant":"full|fast"}` → 返回 variant/available） |
| `HypervisorClient` | 新增 `adviceModelVariant` Q_PROPERTY（QSettings `advice/modelVariant` 持久化），WRITE 时同步 IPC |
| `AdviceSettingsDetail.qml` | 「智能建议助手 → 本地推理」新增模型档位选择（完整版/裁剪版两个按钮） |

切换路径：UI 点选 → `HypervisorClient::setAdviceModelVariant` →
QSettings 落盘 + `advice.set_model` IPC → daemon 重启子进程用新 gguf。

## 运行时依赖（待办）

`AdviceTextWriter` 的子进程协议是「可执行读 stdin 行 JSON、`--model` 给 gguf」，
需要 llama.cpp 的 aarch64 可执行（`llama-cli` 或等价实现，或 `infer_server.py` +
`llama-server`）。当前仓库尚未包含该可执行，部署时需：

1. 交叉编译 llama.cpp（aarch64，静态链接或带 sysroot 库），或
2. 用 `infer_server.py` + `llama-server`（HTTP 后端，端口 11435），
3. 把可执行路径写入 `hypervisor.env`（`ORPI_ADVICE_BACKEND`/`--model` 约定）。

没有可执行时 `available()=false`，建议自动回退规则模板（§4.8），不影响主链路。

## 验证

- 交叉编译（aarch64 / Qt 6.5.3）通过
- 模型文件 sha256 与 manifest 对齐
