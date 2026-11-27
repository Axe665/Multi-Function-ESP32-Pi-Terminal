# 仓库体检：体积、重复与垃圾

> 2026-11-27 实测。目的：上传前说清仓库里各占多少、哪些是重复、哪些不该跟着传。

---

## 一、总量

| 项 | 值 |
|---|---:|
| 跟踪文件数 | 6128 |
| 跟踪文件总大小 | 586 MB |
| `.git` 历史 | 365 MB |
| 未跟踪/已忽略 | `dist/sdk` 3.1 GB、`pi_terminal/build-*` 844 MB、`toolchain` 1.1 GB、`pi-stage653` 636 MB |

GitHub 单文件上限 100 MB，本仓库最大单文件 23 MB（`assets/voices/tae/voice.zhvox`），
**不需要 LFS 也能推**，但 586 MB 的工作树首次 clone 会比较慢。

---

## 二、重复文件：650 组，冗余 99.6 MB

按 sha256 全量比对，内容完全相同的文件有 650 组，去掉副本可省约 **100 MB**。
分布：

| 来源 | 冗余 | 说明 |
|---|---:|---|
| `pi_terminal/third_party/llama-*` | 67.2 MB | 每个 `.so` 存了 `.so` / `.so.1` / `.so.1.0.0` **三份相同内容**，本该是符号链接 |
| `module-devkit/` 与 `sdk/esp-firmware/module-devkit/` | 30.8 MB | SDK 快照里带了一份 module-devkit 副本，与根目录那份大部分同源 |
| `third_party/` 其它 | 1.6 MB | 少数头文件/脚本重复 |

### 为什么不自动去重

1. **llama 的三份 `.so`**：改成符号链接在 Linux/macOS 正常，但 **Windows 上 git
   checkout 会把符号链接落成普通文本文件**，组员在 Windows 上开发会直接坏掉。
   保持三份普通文件是跨平台安全的选择。
2. **`sdk/esp-firmware/module-devkit/`**：它是 SDK 分发快照的一部分，
   `tools/sync_module_devkit.py` 有明确的同步关系。删掉会让 SDK 不自洽。
3. **LVGL 三份**：`module-devkit/examples/smart-planter/`、`sdk/esp-firmware/esp/shared/`、
   `sdk/esp-firmware/module-devkit/examples/` 各带一份，因为 ESP 固件工程要求
   自包含组件目录，删任何一份都会让对应工程编不过。

**结论**：这 100 MB 是「为了跨平台与自包含」付的代价，不算可删的垃圾。
如果一定要瘦身，最安全的是只精简 `sdk/esp-firmware/archive/` 下的历史快照
（当前只有 48 KB，意义不大）。

---

## 三、不该跟着传的（已在 `.gitignore`）

| 类别 | 路径 | 体积 |
|---|---|---:|
| 交叉 SDK | `dist/sdk/`、`toolchain/qt-6.5.3-aarch64/artifacts/` | 4.2 GB |
| 构建目录 | `pi_terminal/build-x86/`、`build-pi653/`、`build-pi-new/` | 844 MB |
| 阶段快照 | `pi-stage653/` | 636 MB |
| 推理模型 | `pi_terminal/models/advice/*.gguf` | 数百 MB |
| 缓存 | `__pycache__/`、`node_modules/`、`sdkconfig`、`managed_components/` | 小 |

这些在 `git status --ignored` 里可见，不会进提交。

---

## 四、值得注意的已跟踪大文件

| 文件 | 大小 | 建议 |
|---|---:|---|
| `pi_terminal/assets/voices/*/voice.zhvox`（9 个） | 8–23 MB | 语音引擎音色包，功能必需，保留 |
| `pi_terminal/models/shared_student/shared_student_int8.orpi` | 19 MB | 端侧规则模型，功能必需，保留 |
| `一屏之内.pptx` | 22 MB | 项目展示 PPT；若是内部材料，可考虑移出公开库 |
| `pi_terminal/tests/media/*.mp4`（2 个） | 8.9 + 9.0 MB | 1080p 播放适配测试素材，测试需要 |
| `third_party/deps/lib/x86_64-linux-gnu/libcrypto.a` | 9.6 MB | 内置依赖，保留 |
| `third_party/sqlite-amalgamation/sqlite3.c` | 8.9 MB | 内置依赖，保留 |

---

## 五、上传建议

- 首次 `git push` 会传约 586 MB 工作树 + 365 MB 历史，网络慢时建议用
  `git push --progress` 并保持连接。
- 如果只想给组员一份可读的完整代码（不要历史），用 `git archive` 生成的 tar.gz，
  体积约 400 MB，解压即用。
- 如果要保留历史、让别人能继续开发，用 `git bundle`（见交付说明）。
