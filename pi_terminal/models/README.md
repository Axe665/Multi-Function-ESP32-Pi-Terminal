# 端内模型目录（pi_terminal/models）

本目录放**端侧运行时实际加载**的模型产物，随整包安装；与仓库根
[`../../models/`](../../models/README.md)（模型发布清单 `model-v1`：shared_student ONNX 的
GitHub Release 下载通道）职责不同，不要混用：

| 目录 | 用途 | 是否入库 |
|---|---|---|
| `pi_terminal/models/advice/` | 文案生成模型（Gemma 3 270M GGUF，full / fast 两档） | **权重不入库**（`.gitignore:96`），清单与模型卡入库 |
| `pi_terminal/models/shared_student/` | 判断侧 INT8 产物 `.orpi` + 参考输出 | 入库（小文件） |
| `models/`（仓库根） | 发布元数据（shared_student ONNX 哈希、训练数据、评估报告） | 只入元数据 |

## advice 模型（附录 G：端侧文案生成）

两份 GGUF 来自 `advice-270m-delivery.tgz` / `advice-270m-pruned-delivery.tgz`，
**随整包发布，不从网络下载**（附录 G「发版」）。权威清单是
[`advice/manifest.json`](advice/manifest.json)，含真实字节数、SHA256、词表与参数量：

| 档位 | 文件 | 字节 | SHA256 前 8 位 | 词表 | 参数量 | 说明书 |
|---|---|---|---|---|---|---|
| `full` | `advice-270m-q4_0.gguf` | 249578176 | `237de084` | 262144 | 268.1 M | 语句更自然，体积大 |
| `fast` | `advice-270m-pruned-q4_0.gguf` | 84844992 | `dfba1bb6` | 39504 | 125.6 M | 词表裁剪，生成更快 |

用途：输入结构化特征（`metric/label/unit/n/mean/std/slope/z/window_ms` + 个人 7 天基线）
与规则候选，输出 ≤40 字中文文案；**判断（趋势/异常/分级）由规则与 ONNX 负责，模型不做诊断**。
详见 [`advice/MODEL-CARD-pruned.md`](advice/MODEL-CARD-pruned.md)。

### 档位选择

- 代码侧默认档位是 `full`（`pi_terminal/src/hypervisor/AdviceTextWriter.h:113`），
  可按档位切换：`advice.set_model` IPC / `adviceModelVariant` QSettings / 设置页按钮。
- 后端按 `variant` 选文件（`AdviceTextWriter.cpp:100-112`、`scripts/advice_backend.py:53-58`），
  首选缺失时回退目录里第一个 `*.gguf`。
- **体积口径提醒**：附录 G 的量化预算是「Q4_0 约 150 MB；中文词表裁剪后约 60–90 MB」。
  `full` 的 238.0 MiB（249578176 字节）超出该预算约 90 MB，`fast` 的 80.9 MiB 落在裁剪档内。
  因此**内存紧张的机型建议用 `fast`**；把默认值改成 `fast` 属于 `src/hypervisor` 作用域，
  本目录不擅自改代码，仅在此标注偏差。

### 安装落点与校验

- CMake 把 `models/advice/` 整目录装到 `share/orange-pi-terminal/models/advice-270m/`
  （`pi_terminal/CMakeLists.txt:1439-1441`），后端可执行装到
  `libexec/orange-pi-terminal/advice-270m`（`:1442-1444`）。
- 目录由 `ORPI_ADVICE_TEXT_DIR` 覆盖；未配置时后端用默认安装路径（`scripts/advice_backend.py:22`）。
- 校验（随包完整性）：

  ```sh
  cd pi_terminal/models/advice
  sha256sum -c <(python3 -c 'import json;d=json.load(open("manifest.json"));[print(f["sha256"]+"  "+f["path"]) for f in d["files"]]')
  ```

  或直接跑仓库根的 `./tools/fetch_models.sh`：它对 `models/manifest.json`（发布资产）照旧下载，
  对 `advice/manifest.json`（`distribution.mode = bundle-only`）**只校验、不下载**，缺失时提示
  「随整包发布」。

### 只有带屏机才需要装

附录 G 要求「只装带屏机 mt-3b-01」；无头机没有文案展示需求，装了只会白占 ≤200 MB 常驻内存。
当前 `AdviceTextWriter::available()`（`pi_terminal/src/hypervisor/AdviceTextWriter.cpp:116-121`）
只判断「可执行 + gguf 存在」，不看机型，因此**是否安装应由部署脚本按机型决定**
（不装模型目录 ⇒ `available()==false` ⇒ 自动回退规则模板，符合方案 §4.8）。
这条属于部署/`src` 侧改动，已记入 `_audit-2026-11-17/fix/edge-uncertain.md`。

## 发布新版本

1. 交付包内更新 gguf，实测 `sha256sum` 与字节数；
2. 更新 `advice/manifest.json` 的 `variants` 与 `files[]`，同步
   `manifest-full.json` / `manifest-fast.json`（历史单档清单，单位与口径以统一清单为准）；
3. 更新 `advice/MODEL-CARD-pruned.md` 的评测与体积；
4. gguf 不入 git，随整包发布；不热更、不从网络下载。
