# 上传到自己的 GitHub 仓库

> 目标仓库：`https://github.com/SomaRia-Meta/Multi-Function-ESP32-Pi-Terminal`
> 本地当前：`feat/xiaotian-next` @ `afa73a5`，`main` 是它的祖先，可以直接推到远端 `main`。

---

## 一、已经准备好的产物

| 产物 | 路径 | 体积 | 用途 |
|---|---|---:|---|
| 工作树快照 | `~/桌面/Multi-Function-ESP32-Pi-Terminal-snapshot-2026-11-27.tar.gz` | 336 MB | 只要代码不要历史，解压即用 |
| 完整历史包 | `~/桌面/Multi-Function-ESP32-Pi-Terminal-2026-11-27.bundle` | 323 MB | 含全部分支与标签，可 `git clone` |

两个包都不含 `dist/sdk`、`build-*`、`pi-stage653`、模型 `.gguf`、`__pycache__`——
这些本来就被 `.gitignore` 排除。

---

## 二、方式 A：从本机直接推（推荐）

本机没有配 GitHub 凭据（`ssh -T git@github.com` 返回 `Permission denied`，
也没有 `gh` / `.netrc`），所以需要先准备一个 PAT（Personal Access Token，勾 `repo` 权限）。

```bash
cd /home/yuanzingo/文档/deepseek-harness/default-workspace/Multi-Function-ESP32-Pi-Terminal

# 1. 不要动 origin（它指向原作者仓库），加一个自己的 remote
git remote add soma https://github.com/SomaRia-Meta/Multi-Function-ESP32-Pi-Terminal.git

# 2. 推主分支（带进度，336 MB 级传输）
git push --progress soma feat/xiaotian-next:main

# 3. 推标签（可选，`sdk-v1` 是交叉 SDK 的 release 锚点）
git push soma --tags
```

PAT 的两种喂法：

```bash
# 交互式：提示输密码时粘贴 PAT
git push soma feat/xiaotian-next:main

# 一次性写进 URL（注意会留在 shell 历史里）
git push https://<用户名>:<PAT>@github.com/SomaRia-Meta/Multi-Function-ESP32-Pi-Terminal.git \
         feat/xiaotian-next:main
```

推完在 GitHub 仓库设置里把默认分支改成 `main`。

---

## 三、方式 B：从 bundle 恢复（不想动本机仓库时）

```bash
cd ~/桌面
git clone Multi-Function-ESP32-Pi-Terminal-2026-11-27.bundle repo-for-upload
cd repo-for-upload
git checkout feat/xiaotian-next
git remote set-url origin https://github.com/SomaRia-Meta/Multi-Function-ESP32-Pi-Terminal.git
git push -u origin feat/xiaotian-next:main
```

bundle 里还带 `main`、`chore/consolidate-2026-11-13` 与两个标签，
需要的话可以一起推。

---

## 四、方式 C：只要一份完整代码（无历史）

```bash
tar xzf ~/桌面/Multi-Function-ESP32-Pi-Terminal-snapshot-2026-11-27.tar.gz -C /tmp/upload
cd /tmp/upload
git init -b main
git add -A
git commit -m "snapshot: 2026-11-27 (feat/xiaotian-next @ afa73a5)"
git remote add origin https://github.com/SomaRia-Meta/Multi-Function-ESP32-Pi-Terminal.git
git push -u origin main
```

这种方式最省流量，但组员看不到演进历史。

---

## 五、注意事项

1. **不要 `git push origin`**：`origin` 指向 `Axe665/Multi-Function-ESP32-Pi-Terminal`，
   那是原作者仓库，没有写权限，而且不是你的目标。
2. **首次推送会传 ~700 MB**（586 MB 工作树 + 365 MB 历史，压缩后约 320 MB 传输量），
   网络慢时保持连接，失败可重试（git 支持断点续传 pack）。
3. **单文件都没超过 100 MB**（最大 23 MB），不需要 Git LFS。
4. **推之前确认默认分支**：GitHub 新建的空仓库默认分支可能是 `main`，
   我们的命令已经用 `feat/xiaotian-next:main` 映射过去。
5. **不要提交 `dist/sdk`**：`.gitignore` 已排除，`git status --ignored` 能看到它。
   组员需要交叉 SDK 时，按 `tools/fetch_artifacts.sh` 从 GitHub Release 拉。
6. 上传后如果要让组员克隆，建议在仓库 README 里补一行
   「本仓库为内部整理版，实现现状以 `docs/architecture/README.md` 与代码为准」。
