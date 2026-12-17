# skills 目录

这里提供四个可复用的 Agent Skills。每个技能的 `SKILL.md` 是通用方法（何时使用、流程、验证与边界），
`references/project-*.md` 是简短的项目适配文件；处理本项目时先读对应适配文件，再按需读仓库文档。
技能的方法不依赖某个项目名，其他项目可以复制技能并替换自己的项目适配文件。

| 技能 | 何时使用 | 本项目适配文件 |
|---|---|---|
| [`debian-packaging/`](debian-packaging/SKILL.md) | 构建、拆包、检查、安装、升级、卸载 Debian 包；排查 RUNPATH、systemd、lintian | [`references/project-pi-terminal.md`](debian-packaging/references/project-pi-terminal.md) |
| [`embedded-device-debugging/`](embedded-device-debugging/SKILL.md) | 授权后诊断、构建、烧录、部署、验证实体设备与固件/模块 | [`references/project-pi-terminal.md`](embedded-device-debugging/references/project-pi-terminal.md) |
| [`qml-settings-ui/`](qml-settings-ui/SKILL.md) | 新增/修改设置项、控件、图标、宿主接线，并做 UI 回归 | [`references/project-pi-terminal.md`](qml-settings-ui/references/project-pi-terminal.md) |
| [`acceptance-toolchain/`](acceptance-toolchain/SKILL.md) | 运行、排查或维护 plan → preflight → apply 验收工具链 | [`references/project-orpi.md`](acceptance-toolchain/references/project-orpi.md) |

每个 `SKILL.md` 的 frontmatter 含 `name`（等于目录名）和 `description`；通用流程只保留影响
正确性的决策、验证和安全边界，不复制通用构建/编译器/QML 教程。项目适配文件优先链接仓库现有
权威文档，不写本机路径、主机、账号、UID、序列号、设备实例 ID、一次性日期或实验状态。

## 安装

支持 Agent Skills 的客户端不会自动发现仓库根下的 `skills/`。安装时把技能复制到该客户端读取的
技能根目录；用 `--target DIR` 或环境变量 `AGENT_SKILLS_DIR` 指定，两者同时存在时 `--target`
优先；两者都未指定时安装器报错并显示用法。

```sh
# 安装到客户端读取的技能根目录
./skills/install-skill.sh <skill> --target <agent-skills-dir>

# 或先设置环境变量
export AGENT_SKILLS_DIR=<agent-skills-dir>
./skills/install-skill.sh <skill>

# 更新已安装的同名技能
./skills/install-skill.sh <skill> --target <agent-skills-dir> --force
```

示例：

```sh
tmp=$(mktemp -d)
./skills/install-skill.sh qml-settings-ui --target "$tmp/skills"
```

安装器会校验：

- 技能名只含小写字母、数字、连字符，且源目录存在；
- 源目录有 `SKILL.md`；
- `SKILL.md` frontmatter 的 `name` 与目录名一致。

校验通过后复制整个技能目录（保留可执行位），并清理 `__pycache__/` 与 `*.pyc`。已存在同名技能时
必须显式 `--force`，且目标目录必须看起来像一个技能目录（含 `SKILL.md`）；不会覆盖源目录或
符号链接目标。技能正文和适配文件始终只从仓库维护，目标目录里是安装副本。

## 验证

- 通用检查：确认新 `SKILL.md` 的 `name` 与目录一致、`description` ≤ 500 字符；用 `grep` 确认
  没有本机路径、私网地址、账号、真实 UID、设备序列号、个人工具目录或一次性记录。
- 安装器：用临时目录验证安装结果、名称校验和缺失目标时的报错，避免写入真实客户端技能目录：

  ```sh
  tmp=$(mktemp -d)
  ./skills/install-skill.sh qml-settings-ui --target "$tmp/skills"
  # 或：AGENT_SKILLS_DIR="$tmp/skills" ./skills/install-skill.sh qml-settings-ui
  find "$tmp/skills" -maxdepth 4 -type f | head

  # 未指定 --target/AGENT_SKILLS_DIR 时应报错并显示用法
  env -u AGENT_SKILLS_DIR ./skills/install-skill.sh qml-settings-ui
  ```

- 验收工具链：迁移后的工具链位于 `acceptance-toolchain/scripts/toolchain/`，离线验证不访问设备或云：

  ```sh
  cd skills/acceptance-toolchain/scripts/toolchain
  PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests -v

  cd ../../../..
  python3 skills/acceptance-toolchain/scripts/toolchain/acceptance.py plan \
    --config skills/acceptance-toolchain/scripts/acceptance.toml
  ```

- 打包、设备与设置界面的具体构建/回归命令以各自适配文件链接的项目文档为准；没有运行目标机或
  真实设备时，README 和技能只报告已完成的离线验证层级。

## 边界

- 技能与适配文件不保存凭据、token、TOTP、私钥、私有配置、本机路径或真实设备/账户标识；
  需要现场值时使用占位符或环境变量。
- 修改技能不会自动更新已安装副本；需要更新时显式运行安装器并说明使用的技能。
- 证据、运行日志和 secrets 环境文件不提交到仓库；详见各技能的边界与项目 `.gitignore`。
